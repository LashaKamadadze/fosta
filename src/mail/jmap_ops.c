// What was done here, carried out on the server: in order, kept on disk until
// it is done, and harmless when done twice. Writing and sending letters is in
// jmap_send.c.
#include "mail/jmap_ops.h"
#include "crypto/crypto.h"
#include "mail/draft_json.h"
#include "mail/parts.h"
#include <math.h>

// ── On disk ─────────────────────────────────────────────────────
static const char *const NAMES[] = {[OP_KEYWORDS] = "keywords", [OP_BOXES] = "boxes", [OP_DESTROY] = "destroy", [OP_BOX_NEW] = "box-new", [OP_BOX_SET] = "box-set",
    [OP_BOX_DEL] = "box-del", [OP_DRAFT] = "draft", [OP_SEND] = "send", [OP_UNSEND] = "unsend", [OP_PUT] = "put", [OP_DEL] = "del", [OP_SIEVE] = "sieve",
    [OP_VACATION] = "vacation", [OP_ANSWER] = "answer", [OP_WITHDRAW] = "withdraw", [OP_FILED] = "filed", [OP_BRING] = "bring"};

static bool is_letter(OpType t) { return t == OP_SEND || t == OP_FILED; } // it may be a finished one

atomic_int jmap_files_due;
void jmap_rec_due(Rec *r, bool due) {
    if (r->due != due) atomic_fetch_add(&jmap_files_due, due ? 1 : -1);
    r->due = due;
}
void jmap_rec_free(Rec *r) {
    if (!r) return;
    jmap_rec_due(r, false);
    op_free(r->op);
    free(r->message_id); free(r->in_reply_to); free(r->references); free(r->answers); free(r->forwards); free(r->email_jid); free(r->submission);
    jmap_strs_free(&r->replaces); jmap_strs_free(&r->left); jmap_strs_free(&r->before); jmap_strs_free(&r->told);
    free(r->bad); free(r->outcome); free(r->main_jid); free(r->refusal); free(r->since); free(r->by);
    for (int i = 0; i < r->along.n; i++) { Along *f = &r->along.v[i]; free(f->blob); free(f->name); free(f->type); buf_free(&f->data); }
    vec_free(&r->along);
    jmap_bring_free(r->come);
    free(r);
}
static void write_list(JW *w, const char *key, char *const *v, int n) {
    if (!n) return;
    jw_key(w, key);
    jw_arr(w);
    for (int i = 0; i < n; i++) jw_str(w, v[i]);
    jw_end_arr(w);
}
static void write_some(JW *w, const char *key, const char *v) { if (v) jw_kstr(w, key, v); }
// Finished, and neither signed nor encrypted: an answer to an invitation, a receipt. It is small, and it stands in the order: were it only in the file beside it, which is written a
// moment later, its words would go alone, and the calendar of whoever asked would learn nothing (635)
static bool open_message(const Op *o) { return o->json && o->draft && !o->draft->sign && !o->draft->encrypt; }
void jmap_rec_write(const Rec *r, Buf *out) {
    const Op *o = r->op;
    JW w = {0};
    jw_obj(&w);
    jw_kstr(&w, "op", NAMES[o->type]);
    jw_kint(&w, "temp", o->temp); jw_kint(&w, "made", r->made); jw_kint(&w, "sendAt", r->send_at); jw_kint(&w, "draftId", r->draft_id);
    jw_kbool(&w, "drafted", r->drafted); jw_kbool(&w, "tried", r->tried); if (r->since) jw_kstr(&w, "since", r->since); jw_kint(&w, "triedAt", r->tried_at);
    write_list(&w, "jids", o->jids, o->n); write_list(&w, "add", o->add, o->n_add); write_list(&w, "remove", o->remove, o->n_remove);
    write_list(&w, "replaces", r->replaces.v, r->replaces.n);
    if (r->own) jw_kbool(&w, "own", true);
    if (*r->whose) jw_kstr(&w, "whose", r->whose);
    if (*r->from_whose) jw_kstr(&w, "fromWhose", r->from_whose);
    write_some(&w, "by", r->by);
    if (o->fresh) jw_kbool(&w, "fresh", true);
    write_some(&w, "refusal", r->refusal);
    if (o->from) { jw_kint(&w, "from", o->from); write_some(&w, "fromJid", o->from_jid); }
    if (o->quiet) jw_kbool(&w, "quiet", true);
    if (o->group) jw_kint(&w, "group", o->group);
    if (o->back) jw_kbool(&w, "back", true);
    if (o->copy) jw_kbool(&w, "copy", true);
    if (r->pauses) { jw_kint(&w, "again", r->again); jw_kint(&w, "pauses", r->pauses); jw_kbool(&w, "some", r->some); if (r->lost) jw_kbool(&w, "lost", true); }
    write_some(&w, "bad", r->bad);
    if (r->outcome) { jw_kint(&w, "part", r->part); jw_kstr(&w, "outcome", r->outcome); write_some(&w, "main", r->main_jid); }
    if (r->said) jw_kbool(&w, "said", true);
    write_list(&w, "left", r->left.v, r->left.n); write_list(&w, "before", r->before.v, r->before.n);
    write_some(&w, "kind", o->kind); write_some(&w, "name", o->name); write_some(&w, "parent", o->parent);
    if (!is_letter(o->type) || open_message(o)) write_some(&w, "json", o->json); // any other finished letter lies in a file of its own
    write_some(&w, "messageId", r->message_id); write_some(&w, "inReplyTo", r->in_reply_to); write_some(&w, "references", r->references);
    write_some(&w, "answers", r->answers); write_some(&w, "forwards", r->forwards); write_some(&w, "email", r->email_jid); write_some(&w, "submission", r->submission);
    if (o->draft) { jw_key(&w, "draft"); jw_obj(&w); draft_put(&w, o->draft, false); jw_end_obj(&w); } // its files lie beside it
    jw_end_obj(&w);
    *out = w.b;
}
static char *dup_str(const Json *j, const char *key) { const char *s = json_str(j, key); return s ? xstrdup(s) : NULL; }
static void read_list(Op *o, const Json *j, const char *key, char ***v, int *n) {
    const Json *l = json_get(j, key);
    for (const Json *x = l && l->type == J_ARR ? l->child : NULL; x; x = x->next) if (x->type == J_STR) op_word(o, v, n, x->str);
}
static void read_strs(const Json *j, const char *key, Strs *out) {
    const Json *l = json_get(j, key);
    for (const Json *x = l && l->type == J_ARR ? l->child : NULL; x; x = x->next) if (x->type == J_STR) jmap_strs_add(out, x->str);
}
Rec *jmap_rec_read(const char *json, size_t n) {
    Arena a = {0};
    const Json *j = json_parse(&a, json, n), *d = json_get(j, "draft");
    const char *name = json_str(j, "op");
    int type = -1;
    for (int i = 0; name && i < COUNT(NAMES); i++) if (str_eq(NAMES[i], name)) type = i;
    if (type < 0) { arena_free(&a); return NULL; }
    Rec *r = xcalloc(1, sizeof *r);
    Op *o = r->op = op_new((OpType)type, 0);
    o->temp = (int)json_int(j, "temp", 0);
    r->made = json_int(j, "made", 0); r->send_at = json_int(j, "sendAt", 0); r->draft_id = 0; // those ids meant something in an earlier run
    r->drafted = json_bool(j, "drafted", false); r->tried = json_bool(j, "tried", false); r->tried_at = json_int(j, "triedAt", 0);
    read_list(o, j, "jids", &o->jids, &o->n); read_list(o, j, "add", &o->add, &o->n_add); read_list(o, j, "remove", &o->remove, &o->n_remove);
    read_strs(j, "replaces", &r->replaces); read_strs(j, "left", &r->left); read_strs(j, "before", &r->before);
    if (json_str(j, "whose")) snprintf(r->whose, sizeof r->whose, "%s", json_str(j, "whose"));
    if (json_str(j, "fromWhose")) snprintf(r->from_whose, sizeof r->from_whose, "%s", json_str(j, "fromWhose"));
    r->by = dup_str(j, "by"); o->fresh = json_bool(j, "fresh", false);
    r->own = json_bool(j, "own", false); o->quiet = json_bool(j, "quiet", false); o->back = json_bool(j, "back", false); o->copy = json_bool(j, "copy", false); o->group = (u32)json_int(j, "group", 0);
    if (json_str(j, "fromJid")) { o->from = (int)json_int(j, "from", 0); o->from_jid = dup_str(j, "fromJid"); }
    r->again = json_int(j, "again", 0); r->pauses = (int)json_int(j, "pauses", 0); r->some = json_bool(j, "some", false); r->lost = json_bool(j, "lost", false); r->bad = dup_str(j, "bad");
    r->part = (int)json_int(j, "part", 0); r->outcome = dup_str(j, "outcome"); r->main_jid = dup_str(j, "main"); r->said = json_bool(j, "said", false); r->refusal = dup_str(j, "refusal");
    o->kind = dup_str(j, "kind"); o->name = dup_str(j, "name"); o->parent = dup_str(j, "parent"); o->json = dup_str(j, "json");
    r->since = dup_str(j, "since"); r->message_id = dup_str(j, "messageId"); r->in_reply_to = dup_str(j, "inReplyTo"); r->references = dup_str(j, "references");
    r->answers = dup_str(j, "answers"); r->forwards = dup_str(j, "forwards"); r->email_jid = dup_str(j, "email"); r->submission = dup_str(j, "submission");
    if (o->type == OP_WITHDRAW) r->draft_id = -(int)json_int(j, "draftId", 0);
    if (d) {
        Draft *t = o->draft = xcalloc(1, sizeof *t);
        r->draft_id = -(int)json_int(j, "draftId", 0); // but they still tell the letters of the queue apart
        draft_take(d, t);
        t->send_at = r->send_at;
    }
    arena_free(&a);
    return r;
}
static bool stays(const Rec *r, int file) { return file >= 0 && is_letter(r->op->type) && r->op->draft && *r->op->draft->letter; } // until the outbox gives it up: engine_back_gone
void jmap_kept_name(const Acc *a, const Rec *r, int file, char out[80]) {
    if (stays(r, file)) { kept_back_name(r->op->draft->letter, r->op->draft->rev, file, out); return; }
    snprintf(out, 80, "%d/%llu/%d", a->id, (unsigned long long)r->key, file); // file -1: the finished letter
}
static void key_of(const Acc *a, const Rec *r, char out[60]) { snprintf(out, 60, "op/%d/%llu", a->id, (unsigned long long)r->key); }
void jmap_rec_save(const Acc *a, const Rec *r) {
    char key[60];
    Buf b = {0};
    key_of(a, r, key);
    jmap_rec_write(r, &b);
    jmap_db_put(jmap_ops_db(), key, b.p, b.n);
    jmap_db_commit(jmap_ops_db(), false);
    buf_free(&b);
}
// Two contacts become one (960). The order for the one that stays is the first of its group, and the others say in `parent` which one that is, "1/171234": they are carried out when the server
// has taken it. What became of it is noted for as long as somebody waits for it, for that may be the queue of another account. Taken back it is the other way round: the one that stays gives
// away what was theirs, and is behind all that are made anew, "1/171234 1/171235" (970)
static bool of_merge(const Op *o) { return o->group && str_eq(o->kind, "ContactCard"); }
void jmap_rec_behind(Rec *r, const Acc *a, const Rec *first) {
    Buf b = {0};
    if (r->op->parent) buf_fmt(&b, "%s ", r->op->parent);
    if (first) buf_fmt(&b, "%d/%llu", a->id, (unsigned long long)first->key); else buf_ch(&b, '-');
    free(r->op->parent);
    r->op->parent = b.p;
}
static void merge_note(const Acc *a, const Rec *r, bool done) { // goes to the disk together with the end of the order
    char key[80];
    if (!of_merge(r->op) || r->op->parent) return;
    snprintf(key, sizeof key, "op-with/%d/%llu", a->id, (unsigned long long)r->key);
    jmap_db_put(jmap_ops_db(), key, done ? "yes" : "no", done ? 3 : 2);
}
typedef enum { FIRST_DONE, FIRST_WAITS, FIRST_FAILED } First;
static First behind_first(const Op *o) {
    First all = FIRST_DONE;
    for (const char *p = of_merge(o) ? o->parent : NULL; p && *p && all != FIRST_FAILED;) {
        char key[80];
        Buf is = {0};
        const int n = (int)strcspn(p, " ");
        snprintf(key, sizeof key, "op/%.*s", MIN(n, 40), p);
        const bool there = jmap_db_has(jmap_ops_db(), key); // asked first: the note is written before that goes
        snprintf(key, sizeof key, "op-with/%.*s", MIN(n, 40), p);
        const bool said = jmap_db_get(jmap_ops_db(), key, &is), yes = said && is.n == 3;
        buf_free(&is);
        if (!yes) all = said || !there ? FIRST_FAILED : FIRST_WAITS;
        p += n;
        p += *p == ' ';
    }
    return all;
}
bool jmap_op_behind(const Op *o, const char *first) {
    const size_t n = strlen(first);
    for (const char *p = str_eq(o->kind, "ContactCard") ? o->parent : NULL; p && *p; p += strcspn(p, " "), p += *p == ' ') if (strcspn(p, " ") == n && !memcmp(p, first, n)) return true;
    return false;
}
void jmap_rec_forget(const Acc *a, const Rec *r) {
    char key[80];
    const Draft *d = r->op->draft;
    key_of(a, r, key);
    jmap_db_del(jmap_ops_db(), key);
    jmap_db_commit(jmap_ops_db(), false);
    if (r->op->type == OP_BRING) jmap_leaving_end(a->id, r->key);
    for (int i = -1; d && i < d->files.n; i++) if (!stays(r, i)) { jmap_kept_name(a, r, i, key); jmap_finished_drop(key); jmap_kept_del(key); }
}
// The files of a letter are copied: the original may be gone by the time it is sent. The program may have ended between the writing of the order and
// that; the next run copies what is still missing
static bool inside(const Rec *r, const OutFile *f) { return is_letter(r->op->type) && (f->path || f->was) && (r->op->draft->sign || r->op->draft->encrypt); } // its blob belongs to the open draft, and goes with that
bool jmap_rec_files(const Rec *r) { bool any = false; for (int i = 0; is_letter(r->op->type) && r->op->draft && i < r->op->draft->files.n; i++) any |= (r->op->draft->files.v[i].path || r->op->draft->files.v[i].was) && (!r->op->draft->files.v[i].blob || inside(r, &r->op->draft->files.v[i])); return any; }
// The finished message of a letter that is signed or encrypted is brought to the disk as soon as the interface has ordered its sending, by a thread of its own: the
// worker may wait for the network for a minute, and a program that is killed meanwhile would have the order, and nothing to send (561). Sealed with our key, as
// all that lies there. So are the files that are only in memory, for they were brought back once before: taken back again, the letter has them from there (572).
// The worker does it itself where this has failed
// due: the order is over, the letter stays in the outbox, and this file of it never got onto the disk: it is written as soon as there is room, and until then nothing is called kept
// (784). path: it is read from there, for it is not in memory
typedef struct { char key[80]; Buf b; bool runs, done, dropped, due; char *path; double at; int tries; } Keeping;
static Vec(Keeping *) keepings;
static pthread_mutex_t keeping_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t keeping_cv = PTHREAD_COND_INITIALIZER;
static bool keeping_runs;
static void keeping_free(int i) { // under keeping_mu
    if (keepings.v[i]->due) atomic_fetch_sub(&jmap_files_due, 1);
    buf_free(&keepings.v[i]->b);
    free(keepings.v[i]->path);
    free(keepings.v[i]);
    vec_del(&keepings, i);
    if (!keepings.n) vec_free(&keepings);
}
static int keeping_find(const char *key) { for (int i = 0; i < keepings.n; i++) if (str_eq(keepings.v[i]->key, key)) return i; return -1; }
static void dropped_del(const Keeping *k) { // it runs; under keeping_mu, but not while the disk deletes it: the window takes that lock as well (890)
    if (!k->dropped) return;
    pthread_mutex_unlock(&keeping_mu);
    jmap_kept_del(k->key);
    pthread_mutex_lock(&keeping_mu);
}
static void *keeping_main(void *user) {
    pthread_mutex_lock(&keeping_mu);
    for (;;) {
        Keeping *k = NULL;
        for (int i = 0; i < keepings.n && !k; i++) if (!keepings.v[i]->done && !keepings.v[i]->due) k = keepings.v[i];
        if (!k) break;
        k->runs = true;
        pthread_mutex_unlock(&keeping_mu);
        const bool ok = jmap_kept_put(k->key, k->b.p, k->b.n);
        pthread_mutex_lock(&keeping_mu);
        dropped_del(k);
        k->runs = false, k->done = true;
        buf_free(&k->b);
        if (k->dropped || !ok) keeping_free(keeping_find(k->key));
        pthread_cond_broadcast(&keeping_cv);
    }
    keeping_runs = false;
    pthread_cond_broadcast(&keeping_cv);
    pthread_mutex_unlock(&keeping_mu);
    return user;
}
void jmap_finished_keep(const Acc *a, const Rec *r) {
    const Draft *d = r->op->draft;
    Vec(Keeping *) all = {0};
    for (int i = -1; i < (d ? d->files.n : 0); i++) {
        const char *p = i < 0 ? r->op->json : d->files.v[i].blob ? NULL : d->files.v[i].data.p;
        const size_t n = i < 0 ? p ? strlen(p) : 0 : d->files.v[i].data.n;
        if (!p || !n) continue;
        Keeping *k = xcalloc(1, sizeof *k);
        jmap_kept_name(a, r, i, k->key);
        buf_add(&k->b, p, n);
        vec_push(&all, k);
    }
    if (!all.n) return;
    pthread_mutex_lock(&keeping_mu);
    for (int i = 0; i < all.n; i++) vec_push(&keepings, all.v[i]);
    vec_free(&all);
    pthread_t t;
    if (!keeping_runs && !pthread_create(&t, NULL, keeping_main, NULL)) keeping_runs = true, pthread_detach(t);
    for (int i = keepings.n; !keeping_runs && i-- > 0;) if (!keepings.v[i]->due) keeping_free(i); // no thread to be had
    pthread_mutex_unlock(&keeping_mu);
}
void jmap_finished_end(void) { // at the end of the program, before the disk is let go
    pthread_mutex_lock(&keeping_mu);
    while (keeping_runs) pthread_cond_wait(&keeping_cv, &keeping_mu);
    while (keepings.n) keeping_free(0);
    pthread_mutex_unlock(&keeping_mu);
}
static void keepings_over(const Rec *r, int file, const char *key) { // the order of r ends, and the outbox keeps the letter
    const OutFile *f = &r->op->draft->files.v[file];
    if ((f->blob && !inside(r, f)) || (!f->data.n && !f->path && !f->was) || jmap_kept_has(key)) return; // the first: it is on the server, or lies there under another name, which the outbox says
    Keeping *k = xcalloc(1, sizeof *k);
    snprintf(k->key, sizeof k->key, "%s", key);
    k->due = true;
    if (f->data.n) buf_add(&k->b, f->data.p, f->data.n); else if (draft_path(f)) k->path = xstrdup(f->path); else if (!draft_photo_get(f, &k->b)) { free(k); return; }
    atomic_fetch_add(&jmap_files_due, 1);
    pthread_mutex_lock(&keeping_mu);
    vec_push(&keepings, k);
    pthread_mutex_unlock(&keeping_mu);
}
static void keepings_again(bool *room) { // by a worker. Not more often than the files of orders (jmap_ops_settled)
    pthread_mutex_lock(&keeping_mu);
    for (int i = 0; i < keepings.n; i++) {
        Keeping *k = keepings.v[i];
        if (!k->due || k->runs || (now_s() < k->at && !*room)) continue;
        k->runs = true;
        pthread_mutex_unlock(&keeping_mu);
        Map m = k->path ? map_file(k->path) : (Map){(const u8 *)k->b.p, k->b.n};
        const bool ok = !m.p || jmap_kept_put(k->key, m.p, m.n); // where it was taken from there is nothing any more: nobody can write it, and the letter says so
        if (k->path) unmap(m);
        pthread_mutex_lock(&keeping_mu);
        dropped_del(k);
        k->runs = false;
        i = -1; // others may have come or gone meanwhile
        for (int n = 0; n < keepings.n && (ok || k->dropped); n++) if (keepings.v[n] == k) { keeping_free(n); k = NULL; break; }
        if (k) { k->at = now_s() + MIN(ldexp(.5, MIN(k->tries, 5)), 10), k->tries++, *room = false; } else *room |= ok;
        pthread_cond_broadcast(&keeping_cv);
    }
    pthread_mutex_unlock(&keeping_mu);
}
static bool finished_kept(const char *key) { // it is there, by that thread. One that is being written is waited for: it is the same disk
    pthread_mutex_lock(&keeping_mu);
    int i;
    while ((i = keeping_find(key)) >= 0 && keepings.v[i]->runs) pthread_cond_wait(&keeping_cv, &keeping_mu);
    const bool done = i >= 0 && keepings.v[i]->done;
    if (i >= 0) keeping_free(i);
    pthread_mutex_unlock(&keeping_mu);
    return done;
}
void jmap_finished_drop(const char *key) { // the letter is over before it was written
    pthread_mutex_lock(&keeping_mu);
    for (int i = keepings.n; i-- > 0;) { // sent again after it had failed there may be two
        if (!str_eq(keepings.v[i]->key, key)) continue;
        if (keepings.v[i]->runs) keepings.v[i]->dropped = true; else keeping_free(i);
    }
    pthread_mutex_unlock(&keeping_mu);
}
static void rec_keep_files(Acc *a, Rec *r) {
    Draft *d = r->op->draft;
    bool found = false, all = true;
    char key[80];
    jmap_kept_name(a, r, -1, key);
    if (is_letter(r->op->type) && r->op->json && !r->late) all = finished_kept(key) || jmap_kept_put(key, r->op->json, strlen(r->op->json));
    for (int i = 0; d && i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        if (f->blob && *f->blob != '#' && !inside(r, f)) continue; // on the server, and in the cache
        jmap_kept_name(a, r, i, key);
        if (r->late && jmap_kept_has(key)) continue;
        if (f->blob && *f->blob == '#') { // from a draft that waits, or waited until a moment ago
            Buf b = {0};
            char *id = jmap_ref_find(a, f->blob);
            if (id) { free(f->blob); f->blob = id; found = true; }
            else if (jmap_kept_get(f->blob + strlen(KEPT_BLOB), &b)) all &= jmap_kept_put(key, b.p, b.n);
            buf_free(&b);
            continue;
        }
        if (f->data.n) { all &= finished_kept(key) || jmap_kept_put(key, f->data.p, f->data.n); continue; }
        Buf photo = {0};
        if (!draft_path(f) && draft_photo_get(f, &photo)) all &= jmap_kept_put(key, photo.p, photo.n);
        buf_free(&photo);
        Map m = draft_path(f) ? map_file(f->path) : (Map){0};
        if (m.p) all &= jmap_kept_put(key, m.p, m.n);
        unmap(m);
    }
    if (found) jmap_rec_save(a, r);
    jmap_rec_due(r, !all);
}
void jmap_ops_keep(Acc *a) { for (int i = 0; i < a->ops.n; i++) if (!a->ops.v[i]->late) rec_keep_files(a, a->ops.v[i]); }
bool jmap_ops_settled(Acc *a) {
    bool ok = jmap_db_settled(jmap_ops_db());
    bool room = false; // where one gets there, the others are tried at once
    for (int pass = 0; pass < 2 && (!pass || room); pass++)
        for (int i = 0; i < a->ops.n; i++) {
            Rec *r = a->ops.v[i];
            if (!r->due || (now_s() < r->due_at && !room)) continue;
            rec_keep_files(a, r);
            room |= !r->due;
            // The interface asks for this with every picture it draws. A full disk is full for a while: writing 20 MB into it a hundred times a second helps nobody (549)
            r->due_at = now_s() + MIN(ldexp(.5, MIN(r->due_tries, 5)), 10);
            r->due_tries++;
        }
    for (int i = 0; i < a->ops.n; i++) ok &= !a->ops.v[i]->due;
    keepings_again(&room);
    return ok && !atomic_load(&jmap_files_due);
}
static int by_key(const void *x, const void *y) {
    u64 a = (*(Rec *const *)x)->key, b = (*(Rec *const *)y)->key;
    return (a > b) - (a < b);
}
void jmap_ops_sort(Acc *a) { if (a->ops.n) qsort(a->ops.v, (size_t)a->ops.n, sizeof *a->ops.v, by_key); }

// ── The end of an op ────────────────────────────────────────────
void jmap_post_done(Acc *a, u64 uid) {
    Post *p = jmap_post_new(a, jmap_run_op_done);
    p->uid = uid;
    jmap_post_send(p);
}
static void ops_remove(Acc *a, Rec *r) {
    for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i] == r) { vec_del(&a->ops, i); break; }
}
void jmap_rec_done(Acc *a, Rec *r) {
    if (r->op->type == OP_SEND) {
        for (int i = 0; i < r->before.n; i++) jmap_sub_over(a, r->before.v[i]);
        jmap_sub_over(a, r->submission);
    }
    // It ends without having deleted the older versions, and one of them only this op may have known: whoever comes next looks again
    if (r->replaces.n && !r->tidied && r->op->draft && r->op->draft->mark) jmap_set_del(&a->looked, r->op->draft->mark);
    if (a->store) jmap_db_commit(a->store, false); // first what came of it, then it is forgotten: in between, one of the two is always on the disk
    a->onward = a->carried = true;
    jmap_rec_forget(a, r);
    jmap_post_done(a, r->uid);
    ops_remove(a, r);
    jmap_rec_free(r);
}
// Where the outbox keeps the letter (refused, in doubt, not with everybody) its order is over, and that is one record with the news. The interface takes the news off the disk
// as soon as the outbox has it, and an order that a kill or a power cut left there alone would send a letter that the outbox calls failed, or show it a second time (596, 609)
atomic_int jmap_linger; // for tests: the worker stands so many milliseconds between the news and whatever else there is to do
static void post_news(Acc *a, int temp, Sent how, const char *why, bool partly, const char *jid) {
    Rec *over = NULL;
    for (int i = 0; how != SENT_YES && i < a->ops.n; i++) if (is_letter(a->ops.v[i]->op->type) && a->ops.v[i]->op->temp == temp) over = a->ops.v[i];
    // Kept until it is told: the program may be ending just now, and the next run has to know
    char key[60];
    JW w = {0};
    jw_obj(&w); jw_kbool(&w, "ok", how == SENT_YES); if (how == SENT_DOUBT) jw_kbool(&w, "doubt", true); jw_kstr(&w, "why", why);
    if (partly) jw_kbool(&w, "partly", true);
    if (jid) jw_kstr(&w, "email", jid);
    jw_end_obj(&w);
    jmap_sent_key(a->id, temp, key);
    if (over && !over->said) { // before: it takes a->mu, which comes before the lock of the store (see "Locks" in store.h). The order still names them, so none is deleted too early
        for (int i = 0; i < over->before.n; i++) jmap_sub_over(a, over->before.v[i]);
        if (over->op->type == OP_SEND) jmap_sub_over(a, over->submission);
    }
    for (int i = 0; over && over->due && over->op->draft && i < over->op->draft->files.n; i++) if (stays(over, i)) { char to[80]; jmap_kept_name(a, over, i, to); keepings_over(over, i, to); } // before the news: no moment in between calls it kept
    jmap_db_together(jmap_ops_db(), true);
    jmap_db_put(jmap_ops_db(), key, w.b.p, w.b.n);
    if (over && over->said) jmap_rec_save(a, over); // the disk is full: it is needed until our notes are there
    else if (over) {
        char mine[60];
        if (how == SENT_DOUBT && over->op->type == OP_SEND) jmap_litter_add(a, over->email_jid); // no second one among the drafts
        key_of(a, over, mine);
        jmap_db_del(jmap_ops_db(), mine);
    }
    jmap_db_together(jmap_ops_db(), false);
    jmap_db_commit(jmap_ops_db(), how != SENT_YES); // for certain, before the order is forgotten: of a letter that has neither, the next run believes that it went (578)
    buf_free(&w.b);
    Post *p = jmap_post_new(a, jmap_run_sent);
    p->num = temp;
    p->kind = how;
    p->flag = partly;
    if (jid) p->b = arena_strndup(&p->arena, jid, strlen(jid));
    if (why) p->a = arena_strndup(&p->arena, why, strlen(why));
    jmap_post_send(p);
    const int linger = atomic_load(&jmap_linger);
    if (linger) nanosleep(&(struct timespec){linger / 1000, linger % 1000 * 1000000l}, NULL);
}
void jmap_post_partly(Acc *a, int temp, Sent how, const char *why, bool partly, const char *jid) { post_news(a, temp, how, why, partly, jid); }
// Sent, and why says who has not got it: that stays with the letter until the person has seen it, as a copy in doubt does (593)
void jmap_post_sent(Acc *a, int temp, Sent how, const char *why) {
    const Rec *r = NULL;
    for (int i = 0; how == SENT_YES && why && *why && i < a->ops.n; i++) if (a->ops.v[i]->op->type == OP_SEND && a->ops.v[i]->op->temp == temp) r = a->ops.v[i];
    if (r) jmap_post_partly(a, temp, SENT_NO, why, true, r->main_jid ? r->main_jid : r->email_jid); else post_news(a, temp, how, why, false, NULL);
}
void jmap_post_unsent(Acc *a, Rec *r, Sent how, const char *why) {
    post_news(a, r->op->temp, how, why, false, NULL);
    jmap_rec_done(a, r);
}
void jmap_post_begun(Acc *a, int temp) {
    Post *p = jmap_post_new(a, jmap_run_begun);
    p->num = temp;
    jmap_post_send(p);
}
void jmap_post_draft(Acc *a, int temp, DraftNews what, const char *why) {
    Post *p = jmap_post_new(a, jmap_run_draft_news);
    p->num = temp;
    p->x = what;
    if (why) p->a = arena_strndup(&p->arena, why, strlen(why));
    jmap_post_send(p);
}
static void drop_op(Acc *a, Rec *r) {
    if (r->op->type <= OP_DESTROY) a->want |= 1u << T_BOX; // while it waited the numbers were not asked for (sync_types)
    log_msg("ops: %s is not needed any more", NAMES[r->op->type]);
    jmap_rec_done(a, r);
}
static void never_was(Acc *a, const Op *o) {
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", o->temp);
    if (o->temp > 0 && !o->n) jmap_set_add(&a->nothing, ref);
}
// An op whose object nobody knows is not let go in silence, unless the person knows already that it never came to be
static void nameless(Acc *a, Rec *r, const char *ref) {
    char name[24];
    snprintf(name, sizeof name, "%.*s", (int)MIN(strcspn(ref, "/"), sizeof name - 1), ref);
    if (jmap_set_has(&a->nothing, name)) { drop_op(a, r); return; }
    jmap_rec_failed(a, r, tr("Something you changed just before Fosta closed did not reach the server. Look at it, and change it again."));
}
static void refusal_put(Acc *a, Rec *r) { // before it is written: what jmap_run_unlocked finds on the disk is known here
    pthread_mutex_lock(&a->mu);
    vec_push(&a->refused, r);
    pthread_mutex_unlock(&a->mu);
}
static void refusal_post(Acc *a, const Rec *r, const char *why) { // see jmap_run_op_failed
    Post *p = jmap_post_new(a, jmap_run_op_failed);
    p->uid = r->uid;
    p->a = arena_strndup(&p->arena, why, strlen(why));
    jmap_post_send(p);
}
void jmap_refusal_tell(Acc *a, Rec *r, const Rec *of) {
    refusal_put(a, r);
    if (of) {
        jmap_db_together(jmap_ops_db(), true);
        jmap_rec_save(a, r);
        jmap_rec_save(a, of);
        jmap_db_together(jmap_ops_db(), false);
    }
    refusal_post(a, r, r->refusal);
}
// What was done with a letter on its way into Sent waits behind the op that puts it there, under "#temp". That one has come to
// nothing: so has this, and the person sees it, for the letter is in doubt again
static void nothing_behind(Acc *a, int temp) {
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", temp);
    for (int i = a->ops.n; i-- > 0;) {
        Rec *r = a->ops.v[i];
        Op *o = r->op;
        int had = o->n;
        if (o->type > OP_DESTROY) continue;
        for (int k = o->n; k-- > r->done;) if (str_eq(o->jids[k], ref)) { free(o->jids[k]); memmove(o->jids + k, o->jids + k + 1, (size_t)(--o->n - k) * sizeof *o->jids); }
        if (o->n == had) continue;
        if (o->n > r->done) jmap_rec_save(a, r); else drop_op(a, r);
    }
}
// ── What goes together ──────────────────────────────────────────
// Spam is a mailbox and a keyword, and so is putting a letter off. Mostly both are one change of the letter on the server. But a
// mailbox may be refused before the letter is even asked about, or the two may be parted by a restart: then the other one is
// not carried out for that letter
static void group_name(const Op *o, const char *jid, char out[600]) { snprintf(out, 600, "=%u/%.500s", o->group, jid); }
static bool group_refused(const Acc *a, const Op *o, const char *jid) {
    char name[600];
    group_name(o, jid, name);
    return o->group && jmap_set_has(&a->nothing, name);
}
// Words that only say where the letter lies, or that it has just come back there: spam, a time to sleep, unread again. When another computer had moved the letter on by the time
// that our order came, they are not true of the place where it lies now (1022). A star, a label and "muted" are the person's word about the letter, and stay
static bool of_the_place(const Op *o) {
    bool all = o->type == OP_KEYWORDS && o->group;
    for (int i = 0; i < o->n_add; i++) all &= str_ieq(o->add[i], "$junk") || str_ieq(o->add[i], "$notjunk") || kw_snooze_time(o->add[i]);
    for (int i = 0; i < o->n_remove; i++) all &= str_ieq(o->remove[i], "$junk") || str_ieq(o->remove[i], "$notjunk") || str_ieq(o->remove[i], "$seen") || kw_snooze_time(o->remove[i]);
    return all;
}
static void group_on(const Op *o, const char *jid, char out[600]) { snprintf(out, 600, "~%u/%.500s", o->group, jid); }
static bool group_moved_on(const Acc *a, const Op *o, const char *jid) {
    char name[600];
    group_on(o, jid, name);
    return jmap_set_has(&a->nothing, name) && of_the_place(o);
}
static void letters_refused(Acc *a, const Op *o) { // shown as the server has them, and its mailboxes with their numbers, though it has none to tell that are new
    if (o->type > OP_DESTROY) return;
    a->boxes_hash = 0;
    a->want |= 1u << T_BOX;
    for (int i = 0; i < o->n; i++) {
        char name[600];
        group_name(o, o->jids[i], name);
        if (*o->jids[i] != '#') jmap_strs_add(&a->reread, o->jids[i]);
        if (o->group) jmap_set_add(&a->nothing, name);
    }
}
static void groups_strip(Acc *a) {
    for (int i = a->ops.n; i-- > 0;) {
        Rec *r = a->ops.v[i];
        Op *o = r->op;
        int had = o->n;
        if (o->type > OP_DESTROY || !o->group) continue;
        for (int k = o->n; k-- > r->done;) {
            if (!group_refused(a, o, o->jids[k]) && !group_moved_on(a, o, o->jids[k])) continue;
            jmap_strs_add(&a->reread, o->jids[k]);
            free(o->jids[k]);
            memmove(o->jids + k, o->jids + k + 1, (size_t)(--o->n - k) * sizeof *o->jids);
        }
        if (o->n == had) continue;
        if (o->n > r->done) jmap_rec_save(a, r); else drop_op(a, r);
    }
}
void jmap_rec_failed(Acc *a, Rec *r, const char *why) { // for good
    log_msg("ops: %s refused: %s", NAMES[r->op->type], why);
    letters_refused(a, r->op);
    if (r->op->type == OP_FILED) {
        char ref[16];
        snprintf(ref, sizeof ref, "#%d", r->op->temp);
        nothing_behind(a, r->op->temp); // before it is written down that this one has failed
        jmap_set_add(&a->nothing, ref); // for what is on its way from the interface just now
    }
    if (is_letter(r->op->type)) { jmap_post_unsent(a, r, r->op->type == OP_FILED ? SENT_DOUBT : SENT_NO, why); return; }
    never_was(a, r->op);
    merge_note(a, r, false);
    ops_remove(a, r);
    char *said = xstrdup(why); // may be r->bad
    refusal_put(a, r);
    // It stays on the disk until it is told: the program may be ending just now. The next run tells it, and does not try it
    // again: what came after it may be done by then, and the last word counts. Only what is to vanish is tried once more
    if (r->op->type != OP_WITHDRAW) free(r->refusal), r->refusal = xstrdup(said), jmap_rec_save(a, r);
    refusal_post(a, r, said);
    free(said);
}
// A part of what was asked: a change of its own, that the server refuses. `of` goes on without those
static void part_failed(Acc *a, Rec *of, const Strs *jids, const char *why) {
    Op *o = of->op;
    Rec *r = xcalloc(1, sizeof *r);
    r->op = op_new(o->type, a->id);
    r->uid = r->key = jmap_key_now(); // no number of the interface's is as large
    r->made = of->made;
    r->own = of->own;
    memcpy(r->whose, of->whose, sizeof r->whose);
    r->refusal = xstrdup(why);
    for (int k = 0; k < jids->n; k++) op_word(r->op, &r->op->jids, &r->op->n, jids->v[k]);
    r->op->group = o->group;
    r->op->quiet = o->quiet;
    r->op->name = o->name ? xstrdup(o->name) : NULL;
    letters_refused(a, r->op);
    for (int k = 0; k < o->n_add; k++) op_word(r->op, &r->op->add, &r->op->n_add, o->add[k]);
    for (int k = 0; k < o->n_remove; k++) op_word(r->op, &r->op->remove, &r->op->n_remove, o->remove[k]);
    int n = 0, done = 0;
    for (int k = 0; k < o->n; k++) {
        if (jmap_strs_has(jids, o->jids[k])) { free(o->jids[k]); continue; }
        done += k < of->done;
        o->jids[n++] = o->jids[k];
    }
    o->n = n;
    of->done = done;
    jmap_refusal_tell(a, r, of);
}
void jmap_op_without(Acc *a, Rec *of, const char *jid, const char *why) {
    Op *o = of->op;
    Strs one = {0};
    jmap_strs_add(&one, jid);
    if (why) part_failed(a, of, &one, why);
    else {
        jmap_strs_add(&a->reread, jid);
        for (int k = o->n; k-- > of->done;) if (str_eq(o->jids[k], jid)) { free(o->jids[k]); memmove(o->jids + k, o->jids + k + 1, (size_t)(--o->n - k) * sizeof *o->jids); }
        jmap_rec_save(a, of);
    }
    jmap_strs_free(&one);
    if (of->done >= o->n) drop_op(a, of);
}
// Whether jmap_refs_in finds it here. Looked for where it can stand: with 20 000 people on their way each answer asks all that still wait
static bool among(char *const *v, int n, const char *ref) { for (int i = 0; i < n; i++) if (str_eq(v[i], ref)) return true; return false; }
static bool names_it(const Rec *r, const char *ref) {
    const Op *o = r->op;
    return among(o->jids, o->n, ref) || among(o->add, o->n_add, ref) || among(o->remove, o->n_remove, ref) || str_eq(o->parent, ref) || among(r->replaces.v, r->replaces.n, ref)
        || (o->draft && str_eq(o->draft->identity, ref)) || (o->json && !is_letter(o->type) && strstr(o->json, ref));
}
void jmap_post_made(Acc *a, const char *kind, int temp, const char *jid) {
    char ref[16];
    if (temp <= 0) return;
    snprintf(ref, sizeof ref, "#%d", temp);
    jmap_ref_set(a, ref, jid);
    Post *p = jmap_post_new(a, jmap_run_made);
    p->a = arena_strndup(&p->arena, kind, strlen(kind));
    p->num = temp;
    p->b = arena_strndup(&p->arena, jid, strlen(jid));
    jmap_post_send(p);
    // Ops that wait name it by its place in this run; after a restart they need the real id
    for (int i = 0; i < a->ops.n; i++) if (names_it(a->ops.v[i], ref)) { jmap_refs_in(a, a->ops.v[i]); jmap_rec_save(a, a->ops.v[i]); }
}
// Every "#17" that has an id by now is replaced
static void ref_replace(Acc *a, char **s) {
    char *id = *s && **s == '#' ? jmap_ref_find(a, *s) : NULL;
    if (id) { free(*s); *s = id; }
}
// "#17" turned out to be a letter that had been here before. Whoever takes "#17" back or deletes it means what was to be made: nothing was, and that one stays
static void theirs_ref(const char *ref, char out[30]) { snprintf(out, 30, "#there%.20s", ref + 1); }
void jmap_ref_theirs(Acc *a, int temp, const char *jid) {
    char ref[16], there[30];
    snprintf(ref, sizeof ref, "#%d", temp);
    theirs_ref(ref, there);
    jmap_ref_set(a, there, jid);
}
static bool is_theirs(Acc *a, const char *ref) {
    char there[30];
    if (*ref != '#') return false;
    theirs_ref(ref, there);
    char *is = jmap_ref_find(a, there);
    free(is);
    return is != NULL;
}
void jmap_refs_in(Acc *a, Rec *r) {
    Op *o = r->op;
    for (int i = 0; i < o->n; i++) if (o->type != OP_DESTROY || !is_theirs(a, o->jids[i])) ref_replace(a, &o->jids[i]);
    for (int i = 0; i < o->n_add; i++) ref_replace(a, &o->add[i]);
    for (int i = 0; i < o->n_remove; i++) ref_replace(a, &o->remove[i]);
    ref_replace(a, &o->parent);
    for (int i = 0; i < r->replaces.n; i++) ref_replace(a, &r->replaces.v[i]);
    if (o->draft) ref_replace(a, &o->draft->identity);
    if (!o->json || is_letter(o->type) || !strchr(o->json, '#')) return;
    Buf out = {0};
    for (const char *s = o->json; *s;) { // "#17" as a value or a key, or at the end of a path
        size_t n = 0;
        if (*s == '#' && s > o->json && (s[-1] == '"' || s[-1] == '/')) {
            n = 1 + strspn(s + 1, "0123456789");
            if (n < 2 || s[n] != '"') n = 0;
        }
        char *ref = n ? xstrndup(s, n) : NULL, *id = ref ? jmap_ref_find(a, ref) : NULL;
        if (id) { buf_str(&out, id); s += n; }
        else buf_ch(&out, *s++);
        free(ref);
        free(id);
    }
    free(o->json);
    o->json = out.p;
}

// ── A draft that the server refuses ─────────────────────────────
static bool deletes(const Rec *gone, const Rec *draft) {
    if (gone->op->type != OP_DESTROY || gone->key < draft->key) return false;
    for (int i = gone->done; i < gone->op->n; i++) {
        const char *jid = gone->op->jids[i];
        if (*jid == '#' ? atoi(jid + 1) == draft->op->temp : jmap_strs_has(&draft->replaces, jid)) return true;
    }
    return false;
}
bool jmap_thrown_away(Acc *a, Rec *draft) {
    bool yes = false;
    for (int i = 0; i < a->ops.n; i++) yes |= deletes(a->ops.v[i], draft);
    if (yes) never_was(a, draft->op), drop_op(a, draft);
    return yes;
}
static void refused_goes(Acc *a, const Rec *gone) { // the person has thrown it away: nobody tries it again
    for (int i = a->ops.n; i-- > 0;) {
        Rec *r = a->ops.v[i];
        if (r->op->type != OP_DRAFT || !r->pauses || !deletes(gone, r)) continue;
        never_was(a, r->op);
        drop_op(a, r);
    }
}

// ── Taking a draft back ─────────────────────────────────────────
static bool covers(const Rec *w, const Rec *r) { // is r a version of the draft that w takes back?
    if (w->op->type != OP_WITHDRAW || r->op->type != OP_DRAFT || r->key > w->key) return false; // what is saved later is meant
    bool same = r->draft_id && r->draft_id == w->draft_id;
    same |= w->op->name && r->op->draft && str_eq(w->op->name, r->op->draft->mark);
    for (int i = 0; i < w->op->n && !same; i++) same = *w->op->jids[i] == '#' && atoi(w->op->jids[i] + 1) == r->op->temp; // saved by an earlier run
    return same;
}
static bool given_back(Acc *a, const Rec *r) { return r->op->type == OP_SEND && !r->tried && !r->submission && !r->some && jmap_taken(a, r->op->temp); }
bool jmap_withdrawn(Acc *a, const Rec *r) {
    // Of an earlier run, and sealed: Encrypt was switched on, and that run ended before the order to take the draft back was written. It is given at the start, right after this one is read (jmap_run_unlocked)
    bool yes = given_back(a, r) || (r->late && r->op->type == OP_DRAFT && r->op->draft && r->op->draft->mark && engine_was_sealed(r->op->draft->mark));
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->incoming.n && !yes; i++) yes = covers(a->incoming.v[i], r);
    pthread_mutex_unlock(&a->mu);
    return yes;
}
static void withdraw_add(Op *o, char ***list, int *n, const char *x) {
    for (int i = 0; i < *n; i++) if (str_eq((*list)[i], x)) return;
    op_word(o, list, n, x);
}
static void withdraw_take(Acc *a, Rec *w) { // out of the queue and off the disk, so that no later run sends it either
    Op *o = w->op;
    for (int i = a->ops.n; i-- > 0;) {
        Rec *r = a->ops.v[i];
        if (!covers(w, r)) continue;
        for (int k = 0; k < r->replaces.n; k++) withdraw_add(o, &o->jids, &o->n, r->replaces.v[k]);
        if (r->email_jid) withdraw_add(o, &o->jids, &o->n, r->email_jid);
        else if (r->tried && r->message_id) withdraw_add(o, &o->add, &o->n_add, r->message_id); // nobody knows whether it got there: to be looked for
        jmap_rec_save(a, w); // before the other is forgotten
        log_msg("ops: a draft is taken back before it went out");
        never_was(a, r->op);
        jmap_rec_done(a, r);
    }
}
// What the interface has pushed since the round began. True: something new
bool jmap_ops_incoming(Acc *a) {
    Vec(Rec *) recs = {0};
    jmap_held_known(a);
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->incoming.n; i++) vec_push(&recs, a->incoming.v[i]);
    a->incoming.n = 0;
    pthread_mutex_unlock(&a->mu);
    bool late = false;
    for (int i = 0; i < recs.n; i++) { late |= recs.v[i]->late; jmap_ops_take(a, recs.v[i]); }
    if (late) jmap_ops_sort(a); // those of an earlier run go first
    bool any = recs.n;
    vec_free(&recs);
    return any;
}
static void arrivals(Acc *a);
static bool must_stop(Acc *a) { // a draft or a letter is being taken back: nothing else comes before that
    bool yes = false;
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->incoming.n; i++) yes |= a->incoming.v[i]->op->type == OP_WITHDRAW || a->incoming.v[i]->op->type == OP_UNSEND;
    pthread_mutex_unlock(&a->mu);
    return yes;
}

// ── Of another store ────────────────────────────────────────────
// True only for a mark that this very account has had before. One that nobody here knows, or none at all, is a mistake of ours: the op goes on
static bool of_another(const Acc *a, Rec *r) {
    if (!*a->whose_is || str_eq(r->whose, a->whose_is) || (*r->whose && str_eq(r->whose, a->whose_also))) return false;
    const bool none = str_eq(r->whose, "-"); // made before this account was ever connected, or while the keyring was closed: there was nothing here with an id
    if (*r->whose && !none && strstr(a->whose_were, r->whose)) return true;
    if (none) { memcpy(r->whose, a->whose_is, sizeof r->whose); return false; }
    log_msg("ops: %s bears the mark \"%s\", which account %d has never had: a mistake of ours, it goes on", NAMES[r->op->type], r->whose, a->id);
    memcpy(r->whose, a->whose_is, sizeof r->whose);
    return false;
}
static bool op_elsewhere(Acc *a, Rec *r) { // it is in the queue. False: it is over
    Op *o = r->op;
    memcpy(r->whose, a->whose_is, sizeof r->whose);
    if (is_letter(o->type) || o->type == OP_DRAFT) return !o->draft || jmap_letter_elsewhere(a, r);
    if (o->type == OP_SIEVE || o->type == OP_VACATION || o->type == OP_UNSEND) return true; // they name nothing by an id. What is called off lies with the old one, or in this queue
    if (o->type == OP_WITHDRAW) {
        bool there = o->n_add;
        for (int i = 0; i < o->n; i++) there |= *o->jids[i] != '#';
        if (there) jmap_rec_failed(a, r, tr("An unencrypted copy of this draft could not be removed from the server. Delete it in Drafts."));
        return !there;
    }
    jmap_rec_failed(a, r, a->set_back ? tr("The mail server has gone back to an older state. What you changed just before was not done. Look at your mail, and do it again.")
                                      : tr("This address is with another mail server now, or another mailbox there. What you changed just before was not done. Look at your mail, and do it again."));
    return false;
}
void jmap_ops_elsewhere(Acc *a) {
    Vec(Rec *) all = {0};
    for (int i = 0; i < a->ops.n; i++) vec_push(&all, a->ops.v[i]);
    for (int i = 0; i < all.n; i++) if (of_another(a, all.v[i])) { Rec *r = all.v[i]; if (op_elsewhere(a, r)) jmap_rec_save(a, r); }
    vec_free(&all);
}

// ── New ones ────────────────────────────────────────────────────
void jmap_ops_take(Acc *a, Rec *r) {
    Op *o = r->op;
    if (r->refusal) { // by the run before, and nobody was told
        if (o->type != OP_WITHDRAW) never_was(a, o);
        letters_refused(a, o);
        jmap_refusal_tell(a, r, NULL);
        return;
    }
    if (a->whose_sure && of_another(a, r)) { // the interface had not heard yet, or it comes late from the disk
        vec_push(&a->ops, r);
        if (!op_elsewhere(a, r)) return;
        ops_remove(a, r);
        jmap_rec_save(a, r);
    }
    if (is_letter(o->type) && !o->json && o->draft && r->late) { // read from the disk: a finished letter lies beside it
        Buf raw = {0};
        char name[80];
        jmap_kept_name(a, r, -1, name);
        if (jmap_kept_get(name, &raw)) o->json = raw.p, jmap_own_name(r); else buf_free(&raw); // under its own name it lies on the server already, perhaps
    }
    if (is_letter(o->type) && o->parent && parts_many(o->json)) { free(o->json); o->json = NULL; } // the kept one knows who has it already. Never begun from one that does not
    if (is_letter(o->type) && !o->json && o->draft && o->parent && (o->draft->sign || o->draft->encrypt)) { // it was in doubt, and the program was started again
        Buf raw = {0};
        char name[80];
        jmap_finished_name(a->id, atoi(o->parent), name);
        if (jmap_kept_get(name, &raw)) o->json = raw.p, jmap_own_name(r); else buf_free(&raw);
    }
    if (o->type == OP_DRAFT || is_letter(o->type)) // an earlier version of this letter that has not gone out yet need not
        for (int i = a->ops.n; i-- > 0;) {
            Rec *old = a->ops.v[i];
            const char *mark = r->op->draft ? r->op->draft->mark : NULL;
            bool named = mark && old->op->draft && old->key < r->key && str_eq(mark, old->op->draft->mark); // an earlier run had another number for it
            if (old->op->type != OP_DRAFT || !(named || (r->draft_id && old->draft_id == r->draft_id))) continue;
            if (old->tried && !old->email_jid && mark) jmap_set_del(&a->looked, mark); // it may have got there
            for (int k = 0; k < old->replaces.n; k++) jmap_strs_add(&r->replaces, old->replaces.v[k]);
            if (old->email_jid) jmap_strs_add(&r->replaces, old->email_jid);
            for (int k = 0; old->again && o->type == OP_DRAFT && k < o->draft->files.n; k++) if (!o->draft->files.v[k].blob) r->again = old->again; // not a new upload with every word that is typed
            if (is_letter(o->type)) never_was(a, old->op); // no draft any more
            else if (old->op->temp > 0 && r->op->temp > 0 && old->op->temp != r->op->temp) { // it goes by the new number now, also for the ops that say the old one
                char was[16], is[16];
                snprintf(was, sizeof was, "#%d", old->op->temp);
                snprintf(is, sizeof is, "#%d", r->op->temp);
                jmap_ref_set(a, was, is);
            }
            if (!r->in_reply_to && old->in_reply_to) { r->in_reply_to = xstrdup(old->in_reply_to); r->references = old->references ? xstrdup(old->references) : NULL; }
            if (o->type == OP_DRAFT && !old->late) jmap_post_draft(a, old->op->temp, DRAFT_DROPPED, NULL);
            drop_op(a, old);
        }
    if (o->type == OP_DRAFT && r->late) r->again = 0; // a new start is a new try
    if (o->type == OP_DESTROY) refused_goes(a, r);
    if (o->type == OP_UNSEND) {
        jmap_db_commit(jmap_ops_db(), true); // the letter lies open again: a power cut must not send it after all. Here, for the interface does not wait for a disk
        for (int i = 0; i < a->ops.n; i++) {
            Rec *old = a->ops.v[i];
            if (old->op->type != OP_SEND || old->op->temp != o->temp || old->tried || old->some || jmap_begun(old)) continue;
            if (!old->email_jid && old->drafted && old->message_id) { // it never left, but may lie among the drafts: the answer to that never came
                op_word(o, &o->add, &o->n_add, old->message_id);
                jmap_rec_save(a, r);
                drop_op(a, old);
                break;
            }
            // It never left. Where it lies among the drafts by now, that one goes, over the list of leftovers: an order to delete it would give up after some errors of the server,
            // and tell the person about a draft that he never saw (586). All in one record: "send" without "take back" would send it after all, and both gone without the list
            // would leave a draft whose Message-ID, that of a letter, nobody looks for (576)
            char send[60], back[60];
            key_of(a, old, send), key_of(a, r, back);
            jmap_db_together(jmap_ops_db(), true);
            jmap_litter_add(a, old->email_jid);
            jmap_db_del(jmap_ops_db(), send);
            jmap_db_del(jmap_ops_db(), back);
            jmap_db_together(jmap_ops_db(), false);
            a->litter_at = 0; // in this very round
            drop_op(a, old);
            jmap_rec_forget(a, r);
            jmap_post_done(a, r->uid);
            jmap_rec_free(r);
            return;
        }
    }
    if (r->late && !r->own && o->type == OP_PUT && o->n && str_eq(o->kind, "CalendarEvent") && o->json && strstr(o->json, "\"calendarIds\"")) {
        // It may have been moved here from another account, and then this id is that of a stranger. Nothing tells which
        vec_push(&a->ops, r);
        jmap_rec_failed(a, r, tr("A change to an event from before the last update was not carried out, because it might have hit another event. Look at your events and change it again."));
        return;
    }
    if (o->type == OP_WITHDRAW) withdraw_take(a, r);
    if (o->type == OP_FILED) { // tried again: from here on the name means something
        char ref[16];
        snprintf(ref, sizeof ref, "#%d", o->temp);
        if (jmap_set_has(&a->nothing, ref)) nothing_behind(a, o->temp), jmap_set_del(&a->nothing, ref);
    }
    for (int i = 0; o->type == OP_DEL && o->back && o->n && i < a->ops.n; i++) { // a move is called off: what was to be made here first
        Rec *made = a->ops.v[i];
        if (made->op->type != OP_PUT || !str_eq(made->op->kind, o->kind) || *o->jids[0] != '#' || made->op->temp != atoi(o->jids[0] + 1)) continue;
        if (made->tried) { made->op->from = 0; jmap_rec_save(a, made); break; } // it may be there: then it goes again
        jmap_rec_forget(a, r); // both, and as one
        jmap_rec_done(a, made);
        jmap_post_done(a, r->uid);
        jmap_rec_free(r);
        return;
    }
    for (int i = 0; o->type == OP_DESTROY && i < a->ops.n; i++) { // a letter of another account is called off, or a copy of one: what was to bring it here first
        Rec *made = a->ops.v[i];
        int at = 0;
        if (made->op->type != OP_BRING || !(o->back || made->op->copy)) continue;
        while (at < o->n && !(o->back ? o->temp == made->op->temp : *o->jids[at] == '#' && atoi(o->jids[at] + 1) == made->op->temp)) at++;
        if (at == o->n) continue;
        made->op->back = true;
        if (made->tried) { jmap_rec_save(a, made); continue; } // it may be here: it is looked for, and then it goes again
        char bring[60], back[60];
        key_of(a, made, bring), key_of(a, r, back);
        jmap_db_together(jmap_ops_db(), true); // both, and as one
        jmap_db_del(jmap_ops_db(), bring);
        if (o->n == 1) jmap_db_del(jmap_ops_db(), back);
        jmap_db_together(jmap_ops_db(), false);
        never_was(a, made->op);
        drop_op(a, made);
        i--;
        if (o->n > 1) continue; // the others are still to go, and this one never was
        jmap_rec_forget(a, r);
        jmap_post_done(a, r->uid);
        jmap_rec_free(r);
        return;
    }
    if (!r->late || r->due) rec_keep_files(a, r);
    vec_push(&a->ops, r);
}

// ── Doing them ──────────────────────────────────────────────────
void jmap_set_error_text(const Json *e, char out[ERR_TEXT]) {
    const struct { const char *type, *text; } KNOWN[] = {
        {"forbidden", tr("The server does not allow this.")}, {"overQuota", tr("Your mailbox is full. Delete something, or ask for more space.")},
        {"tooLarge", tr("This is too large for the server.")}, {"rateLimit", tr("The server is busy. Try again in a few minutes.")},
        {"notFound", tr("This is no longer on the server.")}, {"tooManyKeywords", tr("This letter has as many labels as the server allows.")},
        {"tooManyMailboxes", tr("This letter is in as many mailboxes as the server allows.")}, {"mailboxHasChild", tr("This mailbox contains other mailboxes. Move or delete them first.")},
        {"mailboxHasEmail", tr("This mailbox still contains messages.")}, {"noRecipients", tr("This letter has nobody to go to. Add a recipient.")},
        {"tooManyRecipients", tr("This letter has more recipients than the server allows.")}, {"forbiddenFrom", tr("The server does not let you send from this address.")},
        {"forbiddenMailFrom", tr("The server does not let you send from this address.")}, {"forbiddenToSend", tr("The server does not let this account send mail.")},
        {"cannotUnsend", tr("It has already been sent.")}, {"alreadyExists", tr("This exists already.")}};
    const char *type = json_str(e, "type"), *d = json_str(e, "description");
    for (int i = 0; i < COUNT(KNOWN); i++) if (str_eq(type, KNOWN[i].type)) { snprintf(out, ERR_TEXT, "%s", KNOWN[i].text); return; }
    if (str_eq(type, "invalidRecipients")) {
        const Json *who = json_at(json_get(e, "invalidRecipients"), 0);
        bool named = who && who->type == J_STR;
        snprintf(out, ERR_TEXT, named ? tr("%.150s is not an address mail can go to.") : tr("One of the recipients is not an address mail can go to."), named ? who->str : "");
    } else snprintf(out, ERR_TEXT, d ? tr("The server refused this: %.200s") : tr("The server refused this."), CLIP(d, 200));
}
bool jmap_is_passing(const char *type) { // an error that may be gone in a minute
    return str_eq(type, "serverFail") || str_eq(type, "serverUnavailable") || str_eq(type, "serverPartialFail") || str_eq(type, "rateLimit") || str_eq(type, "stateMismatch");
}
// Of one object. Stalwart joins conversations on its own while letters come in, and says "forbidden" to what is wanted of them in
// that moment: "Another process modified this message, please try again."
static bool momentary(const Json *e) {
    const char *t = json_str(e, "type"), *d = json_str(e, "description");
    return jmap_is_passing(t) || (str_eq(t, "forbidden") && d && str_ifind(d, "try again"));
}
static bool any_momentary(const Json *bad) {
    for (const Json *b = bad && bad->type == J_OBJ ? bad->child : NULL; b; b = b->next) if (momentary(b)) return true;
    return false;
}
static Net make_box(Acc *a, Role role, char **jid, char why[ERR_TEXT]) {
    static const struct { Role r; const char *name, *role; } MADE[] = {
        {ROLE_ARCHIVE, "Archive", "archive"}, {ROLE_SNOOZED, "Snoozed", "snoozed"}, {ROLE_SCHEDULED, "Scheduled", "scheduled"}, {ROLE_TEMPLATES, "Templates", "templates"},
        {ROLE_TRASH, "Trash", "trash"}, {ROLE_JUNK, "Spam", "junk"}, {ROLE_SENT, "Sent", "sent"}, {ROLE_DRAFTS, "Drafts", "drafts"}};
    snprintf(why, ERR_TEXT, "%s", tr("There is no such mailbox."));
    // Looked for first: another computer may have made it since we last saw the mailboxes, or a try of ours whose answer was lost. The server makes no second one of that name,
    // and everything that was archived here without a line would jump back (1025)
    Req g;
    jmap_req_start(&g, a->ses);
    const int l = jmap_req_get(&g, CAP_MAIL, "Mailbox", NULL, 0, NULL);
    const Net seen = jmap_call(a, &g);
    const Json *all = json_get(jmap_req_result(&g, l, "Mailbox/get"), "list"), *have = NULL;
    for (const Json *b = all ? all->child : NULL; b; b = b->next) if (jmap_role_from_name(json_str(b, "role")) == role) { have = b; break; }
    for (int i = 0; i < COUNT(MADE) && !have; i++) for (const Json *b = MADE[i].r == role && all ? all->child : NULL; b && !have; b = b->next)
        if (!json_str(b, "role") && !json_str(b, "parentId") && str_eq(json_str(b, "name"), MADE[i].name)) have = b;
    if (have && json_str(have, "id")) *jid = xstrdup(json_str(have, "id")), jmap_object_tell(a, T_BOX, have), a->want |= 1u << T_BOX;
    if (seen != NET_OK) snprintf(why, ERR_TEXT, "%s", g.err);
    jmap_req_free(&g);
    if (seen != NET_OK || *jid) return seen;
    for (int i = 0; i < COUNT(MADE); i++)
        for (int with = 1; MADE[i].r == role && with >= 0; with--) { // not every server knows every role
            Req q;
            jmap_req_start(&q, a->ses);
            int c = jmap_req_open(&q, CAP_MAIL, "Mailbox/set");
            jw_key(&q.w, "create"); jw_obj(&q.w); jw_key(&q.w, "b"); jw_obj(&q.w);
            jw_kstr(&q.w, "name", MADE[i].name);
            if (with) jw_kstr(&q.w, "role", MADE[i].role);
            jw_kbool(&q.w, "isSubscribed", true);
            jw_end_obj(&q.w); jw_end_obj(&q.w);
            jmap_req_close(&q);
            Net n = jmap_call(a, &q);
            const Json *res = jmap_req_result(&q, c, "Mailbox/set");
            const char *id = json_str(json_path(res, "created/b"), "id");
            if (n != NET_OK) snprintf(why, ERR_TEXT, "%s", q.err);
            else if (id) {
                *jid = xstrdup(id);
                char json[1200];
                snprintf(json, sizeof json, "{\"id\":\"%.500s\",\"name\":\"%s\",\"role\":%s%s%s,\"parentId\":null}", id, MADE[i].name, with ? "\"" : "", with ? MADE[i].role : "null", with ? "\"" : "");
                Arena arena = {0};
                const Json *o = json_parse(&arena, json, strlen(json));
                if (o) jmap_object_tell(a, T_BOX, o); // the interface as well, and now: letters that lie in it may be told before the next sync of mailboxes
                arena_free(&arena);
                a->want |= 1u << T_BOX;
            } else jmap_set_error_text(json_path(res, "notCreated/b"), why);
            jmap_req_free(&q);
            if (n != NET_OK || *jid) return n;
        }
    return NET_REFUSED;
}
// "#17", "#archive" or an id. Mailboxes with a role are made when there is none
Net jmap_box_resolve(Acc *a, const char *ref, char **jid, char why[ERR_TEXT]) {
    *jid = NULL;
    if (*ref != '#') { *jid = xstrdup(ref); return NET_OK; }
    Role role = jmap_role_from_name(ref + 1);
    if (role) {
        const Box *b = jmap_box_by_role(a, role);
        if (!b && !a->parent && !jmap_box_by_role(a, ROLE_INBOX)) { // we do not know the mailboxes yet: none is made beside the real one
            a->want |= 1u << T_BOX;
            return NET_LATER;
        }
        if (!b) return make_box(a, role, jid, why);
        *jid = xstrdup(b->jid);
        return NET_OK;
    }
    *jid = jmap_ref_find(a, ref);
    if (!*jid) snprintf(why, ERR_TEXT, "%s", tr("The mailbox could not be made, so nothing was moved into it."));
    return *jid ? NET_OK : NET_REFUSED;
}
static void path_key(JW *w, const char *top, const char *name) { // "keywords/a~1b"
    Buf b = {0};
    buf_fmt(&b, "%s/", top);
    for (const char *c = name; *c; c++) { if (*c == '~') buf_str(&b, "~0"); else if (*c == '/') buf_str(&b, "~1"); else buf_ch(&b, *c); }
    jw_key(w, b.p);
    buf_free(&b);
}
bool jmap_digits(const char *name) { return *name && !name[strspn(name, "0123456789")]; }
static bool whole_only(const Op *o) {
    for (int i = 0; i < o->n_add; i++) if (jmap_digits(o->add[i])) return true;
    for (int i = 0; i < o->n_remove; i++) if (jmap_digits(o->remove[i])) return true;
    return false;
}
static char *whole_of(const Json *now, const Op *o) { // {"7":true,"b":true}: what the letter has, changed as the op says
    JW w = {0};
    jw_obj(&w);
    for (const Json *x = now && now->type == J_OBJ ? now->child : NULL; x; x = x->next) {
        bool said = x->type != J_BOOL || !x->b;
        for (int i = 0; i < o->n_add; i++) said |= str_eq(o->add[i], x->key);
        for (int i = 0; i < o->n_remove; i++) said |= str_eq(o->remove[i], x->key);
        if (!said) jw_kbool(&w, x->key, true);
    }
    for (int i = 0; i < o->n_add; i++) jw_kbool(&w, o->add[i], true);
    jw_end_obj(&w);
    return w.b.p;
}
// The server has taken it: so it stands in our own copy too, before the op is forgotten. The next sync says the same, but the
// program may end before that, and then the old state would be shown for as long as there is no connection
static void mail_changed(Acc *a, const Op *o, const char *jid, const Strs *lies) { // lies: in these mailboxes, and no other; NULL: as the op says
    char key[600];
    Buf was = {0}, b = {0};
    Arena arena = {0};
    Mail m = {0};
    snprintf(key, sizeof key, "M%.590s", jid);
    if (lies && !lies->n) { jmap_db_del(a->store, key); key[0] = 'E'; jmap_db_del(a->store, key); return; }
    if (jmap_db_get(a->store, key, &was) && jmap_mail_unpack_state(&arena, was.p, was.n, &m)) {
        char ***list = o->type == OP_KEYWORDS ? &m.kw : &m.boxes;
        int *n = o->type == OP_KEYWORDS ? &m.n_kw : &m.n_boxes, k = 0;
        char **now = arena_alloc(&arena, (size_t)(*n + o->n_add + (lies ? lies->n : 0) + 1) * sizeof *now);
        for (int i = 0; i < *n && !lies; i++) {
            bool out = false;
            for (int x = 0; x < o->n_remove; x++) out |= str_eq((*list)[i], o->remove[x]);
            for (int x = 0; x < o->n_add; x++) out |= str_eq((*list)[i], o->add[x]); // once
            if (!out) now[k++] = (*list)[i];
        }
        for (int x = 0; x < o->n_add && !lies; x++) now[k++] = o->add[x];
        for (int x = 0; lies && x < lies->n; x++) now[k++] = lies->v[x];
        *list = now;
        *n = k;
        jmap_mail_pack_state(&m, &b);
        jmap_db_put(a->store, key, b.p, b.n);
    }
    buf_free(&was); buf_free(&b);
    arena_free(&arena);
}
static void object_changed(Acc *a, Type t, const char *jid, const char *json, bool made) { // the same for the others; json: a whole one, or a patch
    Arena arena = {0};
    char key[600];
    Buf b = {0};
    if (!JMAP_TYPES[t].prefix || !json) return;
    snprintf(key, sizeof key, "%c%.590s", JMAP_TYPES[t].prefix, jid);
    const Json *patch = json_parse(&arena, json, strlen(json)), *was = made ? NULL : jmap_db_get(a->store, key, &b) ? json_parse(&arena, b.p, b.n) : NULL;
    Json *now = NULL;
    if (made && patch && patch->type == J_OBJ) {
        now = arena_alloc(&arena, sizeof *now);
        *now = *patch;
        Json *id = arena_alloc(&arena, sizeof *id);
        *id = (Json){.type = J_STR, .key = (char *)"id", .str = arena_strndup(&arena, jid, strlen(jid)), .len = (int)strlen(jid), .next = patch->child};
        now->child = id;
        now->len++;
    } else if (was && patch) now = jmap_json_patched(&arena, was, patch);
    if (now) jmap_object_take(a, t, now);
    buf_free(&b);
    arena_free(&arena);
}
static void object_erased(Acc *a, Type t, const char *jid) { // it stays among the known until the sync has told the interface
    char key[600];
    if (!JMAP_TYPES[t].prefix) return;
    snprintf(key, sizeof key, "%c%.590s", JMAP_TYPES[t].prefix, jid);
    jmap_db_del(a->store, key);
}
typedef struct { Rec *r; int call, from, n; } Part; // some of the ids of one op
static bool elsewhere(const Acc *a, const Json *boxes) { // in the trash or spam and nowhere else
    int n = 0;
    for (const Json *b = boxes ? boxes->child : NULL; b; b = b->next, n++) {
        const Box *t = jmap_box_by_role(a, ROLE_TRASH), *j = jmap_box_by_role(a, ROLE_JUNK);
        if (!(t && str_eq(t->jid, b->key)) && !(j && str_eq(j->jid, b->key))) return false;
    }
    return n;
}
static void put_changes(Req *q, const Op *o) {
    const char *top = o->type == OP_KEYWORDS ? "keywords" : "mailboxIds";
    for (int k = 0; k < o->n_add; k++) { path_key(&q->w, top, o->add[k]); jw_bool(&q->w, true); }
    for (int k = 0; k < o->n_remove; k++) {
        bool both = false;
        for (int i = 0; i < o->n_add; i++) both |= str_eq(o->add[i], o->remove[k]);
        if (!both) { path_key(&q->w, top, o->remove[k]); jw_null(&q->w); }
    }
}
// ── Letters that leave a mailbox ────────────────────────────────
// An order may have waited for seconds, or for days without a connection, and others have been at work: another computer, a
// telephone, a filter. So it is not what we knew when it was given that decides, but where the letter lies now. That is asked
// just before, and carried out only if nothing has changed since (ifInState); else it is asked again
static bool looks(const Rec *r) { return r->op->type == OP_DESTROY || (r->op->type == OP_BOXES && r->op->n_remove) || r->op->group || whole_only(r->op); }
typedef struct {
    const char *jid;
    Rec *words, *place;        // the ops on its keywords, and on where it lies: one of each at most
    const Json *now;           // the Email; NULL: there is none any more
    Strs lies;                 // where it is to lie; none: destroyed
    bool acts, other;          // something is to be done; it ends otherwise than the interface believes
    bool on;                   // somebody has moved it on: it stays there
    bool mute;                 // and then its words are not said either, see of_the_place
} One;
static bool has_word(char *const *v, int n, const char *x) {
    for (int i = 0; i < n; i++) if (str_eq(v[i], x)) return true;
    return false;
}
// trash: NULL while nobody has asked for it. False: it is needed to decide
static bool decide(const Acc *a, One *x, const char *trash) {
    const Op *o = x->place->op;
    const Box *bin = jmap_box_by_role(a, ROLE_TRASH);
    const Json *in = json_get(x->now, "mailboxIds");
    int hit = 0, all = 0;
    jmap_strs_free(&x->lies);
    x->acts = x->other = x->on = false;
    for (const Json *b = in && in->type == J_OBJ ? in->child : NULL; b; b = b->next, all++) {
        bool out = has_word(o->remove, o->n_remove, b->key);
        for (int i = 0; i < o->n_remove && !out; i++) { // "#archive": it had no name yet when the order was given
            const Box *r = *o->remove[i] == '#' ? jmap_box_by_role(a, jmap_role_from_name(o->remove[i] + 1)) : NULL;
            out = r && str_eq(r->jid, b->key);
        }
        hit += out;
        if (!out && !has_word(o->add, o->n_add, b->key)) jmap_strs_add(&x->lies, b->key);
    }
    bool rubbish = elsewhere(a, in), alone = false;
    if (o->type == OP_DESTROY) {
        // An order of an earlier build does not say where it was seen: then only what lies in the trash or the spam, or a draft
        bool whole = o->n_remove ? hit && hit == all : rubbish || json_bool(json_get(x->now, "keywords"), "$draft", false);
        x->acts = hit || whole;
        x->other = !whole;
        if (whole) jmap_strs_free(&x->lies);
        alone = !x->acts;
    } else if (o->n_remove && !hit && !(rubbish && !(bin && has_word(o->add, o->n_add, bin->jid)))) alone = x->other = x->on = true; // moved on by somebody. Out of the rubbish it goes to where it was meant to go
    else {
        x->acts = true;
        bool deletes = bin && o->n_add == 1 && str_eq(o->add[0], bin->jid);
        if (o->n_remove && !hit) jmap_strs_free(&x->lies);
        if (deletes && o->n_remove && x->lies.n) x->other = true; // it lies somewhere else too, so it only leaves
        else for (int i = 0; i < o->n_add; i++) jmap_strs_add(&x->lies, o->add[i]);
        if (!x->lies.n) { // taken out of its last mailbox, because it had lain in another one, too: into the trash, never into nothing
            if (!trash) return false;
            jmap_strs_add(&x->lies, trash);
            x->other = true;
        }
    }
    if (alone) {
        jmap_strs_free(&x->lies);
        for (const Json *b = in ? in->child : NULL; b; b = b->next) jmap_strs_add(&x->lies, b->key);
    }
    return true;
}
static bool lies_so(const Json *in, const Strs *as) {
    int n = 0;
    for (const Json *b = in ? in->child : NULL; b; b = b->next, n++) if (!jmap_strs_has(as, b->key)) return false;
    return n == as->n;
}
static void op_refused(Acc *a, Rec *r, const char *type, const char *said) {
    char why[ERR_TEXT];
    if (jmap_no_access(a, type)) snprintf(why, sizeof why, "%s", tr("This is no longer shared with you."));
    else snprintf(why, sizeof why, tr("The server refused this: %.200s"), CLIP(said ? said : tr("no reason given"), 200));
    jmap_rec_failed(a, r, why);
    jmap_state_forget(a, T_BOX);
    a->want |= 1u << T_EMAIL | 1u << T_BOX;
}
// In what somebody shares a letter may lie in a mailbox of theirs, too, that we cannot see. Stalwart 1.3 asks for the right in that
// one as well, and refuses what every mailbox that we do see would allow (442)
static void letter_error(Acc *a, const Op *o, const char *jid, const Json *error, char out[ERR_TEXT]) {
    jmap_set_error_text(error, out);
    if (!a->parent || !str_eq(json_str(error, "type"), "forbidden")) return;
    const char *right = o->type != OP_KEYWORDS ? "mayRemoveItems" : has_word(o->add, o->n_add, "$seen") || has_word(o->remove, o->n_remove, "$seen") ? "maySetSeen" : "maySetKeywords";
    Req q; // both as they are now: the letter may be out of our reach, or only the right be taken away
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){jid}, 1, "[\"id\",\"mailboxIds\"]"), m = jmap_req_get(&q, CAP_MAIL, "Mailbox", NULL, 0, "[\"id\",\"myRights\"]");
    if (jmap_call(a, &q) == NET_OK) {
        const Json *got = jmap_req_result(&q, c, "Email/get"), *in = json_path(got, "list/0/mailboxIds"), *boxes = json_get(jmap_req_result(&q, m, "Mailbox/get"), "list");
        int lies = 0, may = 0;
        for (const Json *b = in && in->type == J_OBJ ? in->child : NULL; b; b = b->next, lies++)
            for (const Json *x = boxes ? boxes->child : NULL; x; x = x->next) if (str_eq(json_str(x, "id"), b->key)) may += json_bool(json_get(x, "myRights"), right, false);
        const char *who = NULL;
        for (int i = 0; i < a->ses->all.n; i++) if (str_eq(a->ses->all.v[i].jid, a->jid)) who = a->ses->all.v[i].name;
        if (jmap_said_gone(got, jid)) snprintf(out, ERR_TEXT, "%s", tr("This is no longer shared with you."));
        else if (lies && may == lies && who) snprintf(out, ERR_TEXT, tr("The server does not allow this. The letter lies in another mailbox of %.150s too, one that is not shared with you."), who);
    }
    jmap_req_free(&q);
}
static bool taken_out(Acc *a, const One *x) { // then it cannot be destroyed either, only taken out of the mailboxes that we see
    const Json *in = json_get(x->now, "mailboxIds");
    if (!a->parent || !in || !in->child) return false;
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_MAIL, "Email/set");
    jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, x->jid); jw_obj(&q.w);
    for (const Json *b = in->child; b; b = b->next) { path_key(&q.w, "mailboxIds", b->key); jw_null(&q.w); }
    jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    bool ok = jmap_call(a, &q) == NET_OK && json_get(json_get(jmap_req_result(&q, c, "Email/set"), "updated"), x->jid);
    jmap_req_free(&q);
    return ok;
}
bool jmap_others_read(Acc *a, const char *jid) {
    const Set *k = &a->known[T_EMAIL];
    const char *other = NULL;
    for (u32 i = 0; i < k->cap && !other; i++) if (jmap_set_at(k, i) && !str_eq(jmap_set_at(k, i), jid)) other = jmap_set_at(k, i);
    if (!other) return false;
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", &other, 1, "[\"id\",\"mailboxIds\",\"keywords\"]");
    const bool yes = jmap_call(a, &q) == NET_OK && json_get(jmap_req_result(&q, c, "Email/get"), "list");
    jmap_req_free(&q);
    return yes;
}
static bool on_letters(Acc *a, int i) { return a->ops.v[i]->op->type <= OP_DESTROY && !jmap_behind_bring(a, a->ops.v[i]); } // and all of them are here
static Net run_looked(Acc *a, int first) { // the op at `first`, and what fits into the same question
    enum { TURNS = 16 };
    int most = MIN(MIN(a->ses->max_set, a->ses->max_get), 500);
    bool single = false; // one op by itself, to know which one the server does not like
    char *trash = NULL;
    Net r = NET_LATER;
    One *v = xcalloc((size_t)most, sizeof *v);
    for (int turn = 0; turn < TURNS; turn++) {
        Part parts[64];
        Arena arena = {0};
        int n = 0, n_parts = 0;
        for (int i = first; i < a->ops.n && on_letters(a, i) && n_parts < (single ? 1 : COUNT(parts)); i++) {
            Rec *rec = a->ops.v[i];
            const Op *o = rec->op;
            int k = rec->done;
            for (; k < o->n; k++) {
                int at = 0;
                while (at < n && !str_eq(v[at].jid, o->jids[k])) at++;
                Rec **slot = o->type == OP_KEYWORDS ? &v[MIN(at, most - 1)].words : &v[MIN(at, most - 1)].place;
                if (at == most || (at < n && *slot)) break; // the second one of its kind is for the next question
                if (at == n) v[n++] = (One){.jid = arena_strndup(&arena, o->jids[k], strlen(o->jids[k]))}; // the op may be done, and gone, before the others
                *slot = rec;
            }
            if (k > rec->done || !o->n) parts[n_parts++] = (Part){rec, 0, rec->done, k - rec->done};
            if (k < o->n) break;
        }
        Req g, q;
        bool any = false, ask = false;
        jmap_req_start(&g, a->ses);
        int c = jmap_req_open(&g, CAP_MAIL, "Email/get");
        jw_key(&g.w, "ids"); jw_arr(&g.w);
        for (int i = 0; i < n; i++) if (*v[i].jid != '#') jw_str(&g.w, v[i].jid), ask = true;
        jw_end_arr(&g.w);
        jw_key(&g.w, "properties"); jw_raw(&g.w, "[\"id\",\"mailboxIds\",\"keywords\"]");
        jmap_req_close(&g);
        r = ask ? jmap_call(a, &g) : NET_OK;
        const Json *got = ask ? jmap_req_result(&g, c, "Email/get") : NULL, *list = json_get(got, "list");
        const char *state = json_str(got, "state");
        if (r == NET_OK && ask && !got && jmap_no_access(a, jmap_req_error(&g, c))) {
            op_refused(a, a->ops.v[first], jmap_req_error(&g, c), NULL);
            jmap_req_free(&g); arena_free(&arena);
            break;
        }
        if (r == NET_OK && ask && (!list || !state)) { // an error, each time: one of the letters is broken there. It is found, and what was to be done to that one is given up, or nothing else would ever come and go (903)
            Rec *rec = a->ops.v[first];
            const bool more = ++rec->tries < 6, one = n == 1, down = !more && one && !jmap_others_read(a, v[0].jid); // down: it says so of every letter, and that passes
            char why[ERR_TEXT];
            snprintf(why, sizeof why, tr("The server refused this: %.200s"), CLIP(jmap_req_error_text(&g, c) ? jmap_req_error_text(&g, c) : tr("no reason given"), 200));
            if (more || down) r = NET_LATER;
            else if (one) {
                char *jid = xstrdup(v[0].jid);
                jmap_op_without(a, rec, jid, why);
                free(jid);
            }
            jmap_req_free(&g); arena_free(&arena);
            memset(v, 0, (size_t)n * sizeof *v);
            if (more || one) break;
            most = MAX(n / 2, 1), single = true, r = NET_LATER;
            continue;
        }
        int at = 0;
        for (const Json *e = r == NET_OK && list ? list->child : NULL; e; e = e->next) { // mostly in the order in which they were asked for
            const char *id = json_str(e, "id");
            for (int k = 0; id && k < n; k++, at++) if (str_eq(v[at % n].jid, id)) { v[at % n].now = e; break; }
        }
        Vec(const char *) names = {0};
        for (int i = 0; i < n; i++) if (*v[i].jid != '#') vec_push(&names, v[i].jid);
        if (r == NET_OK && ask && !jmap_whole(a, names.v, names.n, got)) r = NET_LATER;
        vec_free(&names);
        for (int i = 0; i < n && r == NET_OK; i++) {
            One *x = &v[i];
            if (!x->now || !x->place || decide(a, x, trash)) continue;
            char why[ERR_TEXT];
            r = jmap_box_resolve(a, "#trash", &trash, why);
            if (r == NET_OK) decide(a, x, trash);
            else if (r == NET_REFUSED) { r = NET_OK; x->acts = false; x->other = true; for (const Json *b = json_get(x->now, "mailboxIds")->child; b; b = b->next) jmap_strs_add(&x->lies, b->key); }
        }
        jmap_req_start(&q, a->ses);
        c = jmap_req_open(&q, CAP_MAIL, "Email/set");
        if (state) jw_kstr(&q.w, "ifInState", state);
        for (int pass = 0; pass < 2 && r == NET_OK; pass++) {
            jw_key(&q.w, pass ? "destroy" : "update");
            if (pass) jw_arr(&q.w); else jw_obj(&q.w);
            for (int i = 0; i < n; i++) {
                One *x = &v[i];
                x->mute = x->on && x->words && x->words->op->group == x->place->op->group && of_the_place(x->words->op);
                const bool words = x->words && !x->mute;
                bool dies = x->now && x->place && x->acts && !x->lies.n;
                bool moves = x->now && x->place && x->acts && x->lies.n && !lies_so(json_get(x->now, "mailboxIds"), &x->lies);
                if (pass) { if (dies) jw_str(&q.w, x->jid), any = true; continue; }
                if (!x->now || dies || (!moves && !words)) continue;
                any = true;
                jw_key(&q.w, x->jid);
                jw_obj(&q.w);
                if (moves) {
                    jw_key(&q.w, "mailboxIds"); jw_obj(&q.w);
                    for (int k = 0; k < x->lies.n; k++) jw_kbool(&q.w, x->lies.v[k], true);
                    jw_end_obj(&q.w);
                    // Out of the spam by an order that knew nothing of it: then it is not marked as spam any more either (1022)
                    const Box *spam = jmap_box_by_role(a, ROLE_JUNK);
                    const Json *was = json_get(x->now, "keywords");
                    if (spam && json_get(json_get(x->now, "mailboxIds"), spam->jid) && !jmap_strs_has(&x->lies, spam->jid) && json_get(was, "$junk") &&
                        !(words && (whole_only(x->words->op) || has_word(x->words->op->add, x->words->op->n_add, "$junk") || has_word(x->words->op->remove, x->words->op->n_remove, "$junk")))) {
                        path_key(&q.w, "keywords", "$junk"); jw_null(&q.w);
                    }
                }
                if (words && whole_only(x->words->op)) {
                    char *json = whole_of(json_get(x->now, "keywords"), x->words->op);
                    jw_key(&q.w, "keywords"); jw_raw(&q.w, json);
                    free(json);
                } else if (words) put_changes(&q, x->words->op);
                jw_end_obj(&q.w);
            }
            if (pass) jw_end_arr(&q.w); else jw_end_obj(&q.w);
        }
        jmap_req_close(&q);
        if (r == NET_OK && any) r = jmap_call(a, &q);
        const Json *res = r == NET_OK && any ? jmap_req_result(&q, c, "Email/set") : NULL;
        const char *type = r == NET_OK && any && !res ? jmap_req_error(&q, c) : NULL;
        bool again = false;
        if (r == NET_OK && any && !res) {
            if (str_eq(type, "stateMismatch")) { // somebody was faster. In a busy mailbox fewer at a time
                again = true;
                if (turn > 1) most = MAX(most / 4, 1);
                r = NET_LATER;
            } else if ((!type || jmap_is_passing(type)) && ++a->ops.v[first]->tries < 6) r = NET_LATER;
            else if (n_parts > 1) again = single = true;
            else op_refused(a, a->ops.v[first], type, jmap_req_error_text(&q, c));
        } else if (r == NET_REFUSED && n_parts > 1) again = single = true;
        else if (r == NET_REFUSED) { jmap_rec_failed(a, a->ops.v[first], any && *q.err ? q.err : g.err); r = NET_OK; }
        else if (r == NET_OK && (any_momentary(json_get(res, "notUpdated")) || any_momentary(json_get(res, "notDestroyed"))) && (turn < 6 || ++a->ops.v[first]->tries < 7)) {
            again = turn < 6; // all of it once more, soon one order and fewer letters at a time: those that have gone are seen where they lie now. After some seconds the worker does something else first
            single |= turn > 0;
            if (turn > 1) most = MAX(most / 8, 1);
            r = NET_LATER;
            if (again) nanosleep(&(struct timespec){0, MIN(50000000l << MIN(turn, 3), 400000000l)}, NULL);
        } else if (r == NET_OK) for (int i = 0; i < n_parts && r == NET_OK; i++) {
            Rec *rec = parts[i].r;
            const Op *o = rec->op;
            char why[ERR_TEXT] = "";
            Strs refused = {0}, told = {0};
            const Json *bad[] = {json_get(res, "notUpdated"), json_get(res, "notDestroyed")};
            for (int k = parts[i].from; k < parts[i].from + parts[i].n; k++) {
                const One *x = v;
                while (!str_eq(x->jid, o->jids[k])) x++;
                const Json *no = json_get(bad[0], x->jid) ? json_get(bad[0], x->jid) : json_get(bad[1], x->jid);
                if (!x->now && *x->jid != '#' && !jmap_said_gone(got, x->jid)) { // not one word about it, however often it was asked
                    if (!*why) snprintf(why, sizeof why, "%s", tr("The server refused this."));
                    jmap_strs_add(&refused, x->jid);
                    continue;
                }
                bool none = !x->now || (no && str_eq(json_str(no, "type"), "notFound"));
                if (none && a->parent && o->type != OP_DESTROY) { // taken back from us, more likely than deleted: what was done to it is not done
                    if (group_refused(a, o, x->jid)) { jmap_strs_add(&a->reread, x->jid); continue; }
                    if (!*why) snprintf(why, sizeof why, "%s", tr("This is no longer shared with you."));
                    jmap_strs_add(&refused, x->jid);
                    continue;
                }
                if (none && o->type == OP_DESTROY && *x->jid != '#') mail_changed(a, o, x->jid, &(Strs){0}); // by us, and the answer was lost: not to be shown again by a run that finds no line
                if (none) { // deleted from somewhere else, or its conversation was joined and it has another id: nothing left to do
                    if (x->other) jmap_strs_add(&rec->told, x->jid); else if (*x->jid != '#') jmap_unsure(a, x->jid);
                    continue;
                }
                if (no && group_refused(a, o, x->jid)) { jmap_strs_add(&a->reread, x->jid); continue; } // told with the other half of it
                if (no && o->type == OP_DESTROY && taken_out(a, x)) { jmap_strs_add(&a->reread, x->jid); continue; }
                if (no) { if (!*why) letter_error(a, o, x->jid, no, why); jmap_strs_add(&refused, x->jid); continue; }
                if (o->type == OP_DESTROY && o->name && !x->acts) { // it has gone into another account, and somebody has put it elsewhere here meanwhile: that one stays
                    Post *p = jmap_post_new(a, jmap_run_twice);
                    p->a = "somebody has moved it there meanwhile";
                    jmap_post_send(p);
                    Buf b = {0};
                    buf_fmt(&b, "M%s", x->jid); // out of our own store, for the interface has let go of it (jmap_run_mails)
                    pthread_mutex_lock(&a->mu);
                    vec_push(&a->again, b.p);
                    pthread_mutex_unlock(&a->mu);
                }
                if (rec == x->words && x->mute) { jmap_strs_add(&rec->told, x->jid); continue; }
                if (rec == x->place && x->on && o->group) { char name[600]; group_on(o, x->jid, name); jmap_set_add(&a->nothing, name); } // its words may be in the next question
                if (o->type == OP_KEYWORDS) { if (!x->place || x->lies.n) mail_changed(a, o, x->jid, NULL); }
                else mail_changed(a, o, x->jid, &x->lies);
                if (rec == x->place && x->other) jmap_strs_add(&rec->told, x->jid);
            }
            if (parts[i].n && !refused.n && !single) rec->tries = 0; // else the broken one among them would be looked for from the start
            rec->done += parts[i].n;
            if (refused.n) part_failed(a, rec, &refused, why); // these go back to what the server says; the others are done
            a->want |= 1u << T_EMAIL | 1u << T_BOX;
            if (rec->done >= o->n) { told = rec->told; rec->told = (Strs){0}; jmap_rec_done(a, rec); }
            if (refused.n) r = jmap_sync_fetch_known(a, (const char *const *)refused.v, refused.n);
            if (told.n && r == NET_OK) r = jmap_sync_fetch_known(a, (const char *const *)told.v, told.n);
            jmap_strs_free(&refused); jmap_strs_free(&told);
        }
        jmap_req_free(&g); jmap_req_free(&q);
        for (int i = 0; i < n; i++) jmap_strs_free(&v[i].lies);
        memset(v, 0, (size_t)n * sizeof *v);
        arena_free(&arena);
        if (!again) break;
    }
    free(v); free(trash);
    jmap_db_commit(a->store, false);
    return r;
}
static Net run_emails(Acc *a, int first) { // a run of ops on emails, in as few requests as possible
    while (first < a->ops.n) {
        Req q;
        Part parts[16];
        int n = 0, ids = 0, most = MIN(a->ses->max_set, 500);
        if (!on_letters(a, first)) return NET_OK;
        for (int i = first; i < a->ops.n && on_letters(a, i); i++) { // names first: that may take a request of its own
            Op *o = a->ops.v[i]->op;
            jmap_refs_in(a, a->ops.v[i]);
            for (int k = 0; o->type == OP_BOXES && k < o->n_add; k++) {
                char *id, why[ERR_TEXT];
                if (*o->add[k] != '#') continue;
                Net r = jmap_box_resolve(a, o->add[k], &id, why);
                if (r == NET_REFUSED) { jmap_rec_failed(a, a->ops.v[i], why); a->want |= 1u << T_EMAIL; i--; break; }
                if (r != NET_OK) return r;
                free(o->add[k]);
                o->add[k] = id;
            }
        }
        for (int i = first; i < a->ops.n && on_letters(a, i); i++) {
            const Op *o = a->ops.v[i]->op;
            for (int k = a->ops.v[i]->done; k < o->n; k++) if (*o->jids[k] == '#' && !jmap_set_has(&a->nothing, o->jids[k])) {
                if (o->type == OP_DESTROY) { jmap_set_add(&a->nothing, o->jids[k]); continue; } // it is to go, and never was: that is no news to anybody (563)
                nameless(a, a->ops.v[i], o->jids[k]);
                i--;
                break;
            }
        }
        groups_strip(a);
        if (first >= a->ops.n || !on_letters(a, first)) return NET_OK;
        if (looks(a->ops.v[first])) {
            Net r = run_looked(a, first);
            if (r != NET_OK) return r;
            continue;
        }
        jmap_req_start(&q, a->ses);
        for (int i = first; i < a->ops.n && n < MIN(a->ses->max_calls, COUNT(parts)) && ids < most; i++) {
            Rec *r = a->ops.v[i];
            const Op *o = r->op;
            if (!on_letters(a, i) || looks(r)) break;
            Part *p = &parts[n++];
            *p = (Part){r, jmap_req_open(&q, CAP_MAIL, "Email/set"), r->done, MIN(o->n - r->done, most - ids)};
            ids += p->n;
            jw_key(&q.w, "update"); jw_obj(&q.w);
            for (int k = p->from; k < p->from + p->n; k++) {
                if (*o->jids[k] == '#') continue; // it never came to be
                jw_key(&q.w, o->jids[k]);
                jw_obj(&q.w);
                put_changes(&q, o);
                jw_end_obj(&q.w);
            }
            jw_end_obj(&q.w);
            jmap_req_close(&q);
            if (p->from + p->n < o->n) break; // the rest of it before anything later
        }
        Net r = jmap_call(a, &q);
        for (int i = 0; r == NET_OK && i < n; i++) {
            Part *p = &parts[i];
            const Op *o = p->r->op;
            const Json *res = jmap_req_result(&q, p->call, "Email/set");
            if (!res) {
                const char *type = jmap_req_error(&q, p->call);
                if ((!type || jmap_is_passing(type)) && ++p->r->tries < 6) { r = NET_LATER; break; }
                op_refused(a, p->r, type, jmap_req_error_text(&q, p->call));
                continue;
            }
            const Json *bad = json_get(res, "notUpdated");
            if (any_momentary(bad) && ++p->r->tries < 7) { r = NET_LATER; break; }
            char why[ERR_TEXT] = "";
            Strs refused = {0};
            for (const Json *b = bad && bad->type == J_OBJ ? bad->child : NULL; b; b = b->next) {
                bool none = str_eq(json_str(b, "type"), "notFound");
                if (none && !a->parent) { jmap_unsure(a, b->key); continue; } // deleted from somewhere else: nothing left to do
                if (none && !*why) snprintf(why, sizeof why, "%s", tr("This is no longer shared with you."));
                if (!*why) letter_error(a, o, b->key, b, why);
                jmap_strs_add(&refused, b->key);
            }
            for (int k = p->from; k < p->from + p->n; k++) if (*o->jids[k] != '#' && !jmap_strs_has(&refused, o->jids[k])) mail_changed(a, o, o->jids[k], NULL);
            p->r->done += p->n;
            if (refused.n) part_failed(a, p->r, &refused, why);
            a->want |= 1u << T_EMAIL | 1u << T_BOX;
            if (p->r->done >= o->n) jmap_rec_done(a, p->r);
            if (refused.n) r = jmap_sync_fetch_known(a, (const char *const *)refused.v, refused.n);
            jmap_strs_free(&refused);
        }
        jmap_req_free(&q);
        jmap_db_commit(a->store, false);
        if (r == NET_REFUSED) { jmap_rec_failed(a, a->ops.v[first], q.err); continue; }
        if (r != NET_OK) return r;
    }
    return NET_OK;
}

// ── Mailboxes ───────────────────────────────────────────────────
static const char *find_box(const Json *list, const char *name, const char *parent) {
    for (const Json *b = list ? list->child : NULL; b; b = b->next)
        if (str_eq(json_str(b, "name"), name) && str_eq(json_str(b, "parentId"), parent)) return json_str(b, "id");
    return NULL;
}
static Net run_box_new(Acc *a, Rec *r) {
    Op *o = r->op;
    char why[ERR_TEXT] = "", *parent = NULL;
    jmap_refs_in(a, r);
    if (o->parent) { Net n = jmap_box_resolve(a, o->parent, &parent, why); if (n == NET_REFUSED) { jmap_rec_failed(a, r, why); return NET_OK; } if (n != NET_OK) return n; }
    Req q;
    jmap_req_start(&q, a->ses);
    // Look first: it may have been made already, by a try whose answer got lost, or by another device
    int l = jmap_req_get(&q, CAP_MAIL, "Mailbox", NULL, 0, "[\"id\",\"name\",\"parentId\",\"myRights\"]");
    Net n = jmap_call(a, &q);
    const Json *all = json_get(jmap_req_result(&q, l, "Mailbox/get"), "list");
    const char *have = find_box(all, o->name, parent);
    char *id = have ? xstrdup(have) : NULL;
    // In a mailbox that somebody shares with us a new one belongs to them, and only they see it, unless it is said while it is being
    // made what we may do there: as much as in the one around it. Afterwards nobody but the owner can say so (394)
    Buf rights = {0};
    if (a->parent && parent && a->ses->me)
        for (const Json *b = all ? all->child : NULL; b; b = b->next)
            if (str_eq(json_str(b, "id"), parent)) json_write(json_get(b, "myRights"), &rights);
    jmap_req_free(&q);
    if (n == NET_OK && !id) {
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, CAP_MAIL, "Mailbox/set");
        jw_key(&q.w, "create"); jw_obj(&q.w); jw_key(&q.w, "b"); jw_obj(&q.w);
        jw_kstr(&q.w, "name", o->name ? o->name : ""); jw_kstr(&q.w, "parentId", parent); jw_kbool(&q.w, "isSubscribed", true);
        if (rights.n) {
            Arena arena = {0};
            const Json *mine = json_parse(&arena, rights.p, rights.n);
            jw_key(&q.w, "shareWith"); jw_obj(&q.w); jw_key(&q.w, a->ses->me); jw_obj(&q.w);
            for (const Json *x = mine ? mine->child : NULL; x; x = x->next) if (x->type == J_BOOL && x->b) jw_kbool(&q.w, x->key, true);
            jw_end_obj(&q.w); jw_end_obj(&q.w);
            arena_free(&arena);
        }
        jw_end_obj(&q.w); jw_end_obj(&q.w);
        jmap_req_close(&q);
        n = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, "Mailbox/set");
        const char *made = json_str(json_path(res, "created/b"), "id");
        if (made) id = xstrdup(made);
        else if (n == NET_OK) jmap_set_error_text(json_path(res, "notCreated/b"), why);
        else memcpy(why, q.err, sizeof why);
        jmap_req_free(&q);
    }
    buf_free(&rights);
    char *box_in = parent;
    a->want |= 1u << T_BOX;
    if (id) {
        JW w = {0};
        jw_obj(&w); jw_kstr(&w, "name", o->name ? o->name : ""); jw_kstr(&w, "parentId", box_in); jw_end_obj(&w);
        if (!jmap_set_has(&a->known[T_BOX], id)) object_changed(a, T_BOX, id, w.b.p, true);
        buf_free(&w.b);
        free(box_in);
        jmap_post_made(a, "", o->temp, id); jmap_rec_done(a, r); free(id); return NET_OK; } // its name first: nothing pending means that all is known
    free(box_in);
    if (n != NET_OK && n != NET_REFUSED) return n;
    jmap_rec_failed(a, r, why);
    return NET_OK;
}
// One object of any kind, changed: the shape most ops have
static Net set_one(Acc *a, Cap cap, const char *type, const char *verb, const char *id, const char *json, const char *extra, char **made, char why[ERR_TEXT], bool *passing, char bad[128]) {
    char m[64], path[64];
    Req q;
    *passing = false;
    if (bad) *bad = 0;
    if (made) *made = NULL;
    snprintf(m, sizeof m, "%s/set", type);
    if (!a->ses->account[cap]) { snprintf(why, ERR_TEXT, "%s", tr("The mail server cannot do this.")); return NET_REFUSED; }
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, cap, m);
    if (extra) { jw_key(&q.w, extra); jw_bool(&q.w, true); }
    jw_key(&q.w, verb);
    if (str_eq(verb, "destroy")) { jw_arr(&q.w); jw_str(&q.w, id); jw_end_arr(&q.w); }
    else { jw_obj(&q.w); jw_key(&q.w, id); jw_raw(&q.w, json); jw_end_obj(&q.w); }
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *res = jmap_req_result(&q, c, m), *e;
    snprintf(path, sizeof path, "not%c%s%s", verb[0] - 32, verb + 1, str_eq(verb, "destroy") ? "ed" : "d");
    if (n != NET_OK) { snprintf(why, ERR_TEXT, "%s", q.err); }
    else if (!res) {
        const char *t = jmap_req_error(&q, c), *text = jmap_req_error_text(&q, c);
        *passing = !t || jmap_is_passing(t);
        snprintf(why, ERR_TEXT, tr("The server refused this: %.200s"), CLIP(text ? text : tr("no reason given"), 200));
        n = NET_REFUSED;
    } else if ((e = json_get(json_get(res, path), id))) {
        const char *t = json_str(e, "type");
        *passing = momentary(e);
        jmap_set_error_text(e, why);
        const Json *p = json_at(json_get(e, "properties"), 0);
        if (bad && str_eq(t, "invalidProperties")) snprintf(bad, 128, "%s", p && p->type == J_STR ? p->str : "?");
        if (bad && (str_eq(t, "notFound") || str_eq(t, "mailboxHasEmail"))) snprintf(bad, 128, "%s", t);
        n = NET_REFUSED;
    } else if (made) {
        const char *x = json_str(json_get(json_get(res, "created"), id), "id");
        if (x) *made = xstrdup(x);
        else { snprintf(why, ERR_TEXT, "%s", tr("The server gave no answer to this.")); n = NET_REFUSED; }
    }
    jmap_req_free(&q);
    return n;
}
// NET_OK: this op has ended, one way or the other
static Net conclude(Acc *a, Rec *r, Net n, const char *why, bool passing, Type t) {
    if (n == NET_OK) { merge_note(a, r, true); jmap_rec_done(a, r); a->want |= 1u << t; return NET_OK; }
    if (n != NET_REFUSED) return n;
    if (passing && ++r->tries < 6) return NET_LATER;
    jmap_rec_failed(a, r, why);
    jmap_state_forget(a, t); // everything of this kind again: the interface shows something that did not happen
    a->want |= 1u << t;
    return NET_OK;
}
static Net empty_box(Acc *a, const char *id, char why[ERR_TEXT]) { // into the trash with what we never saw of it; what lies in another one too only leaves
    Net n = NET_OK;
    char *trash = NULL;
    if (a->parent && !jmap_box_by_role(a, ROLE_TRASH)) { snprintf(why, ERR_TEXT, "%s", tr("This mailbox still holds letters, and there is no trash for them, so it stays.")); return NET_REFUSED; } // none is made for somebody else (781)
    if ((n = jmap_box_resolve(a, "#trash", &trash, why)) != NET_OK) return n;
    for (int round = 0; n == NET_OK && round < 1000; round++) {
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, CAP_MAIL, "Email/query");
        jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "inMailbox", id); jw_end_obj(&q.w);
        jw_kint(&q.w, "limit", MIN(a->ses->max_set, a->ses->max_get));
        jmap_req_close(&q);
        int g = jmap_req_open(&q, CAP_MAIL, "Email/get");
        jmap_req_ref(&q, "#ids", c, "Email/query", "/ids");
        jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"mailboxIds\"]");
        jmap_req_close(&q);
        n = jmap_call(a, &q);
        const Json *letters = json_get(jmap_req_result(&q, g, "Email/get"), "list");
        const Json *ids = json_get(jmap_req_result(&q, c, "Email/query"), "ids");
        int left = ids && letters ? letters->len : 0;
        if (left) {
            Req s;
            jmap_req_start(&s, a->ses);
            c = jmap_req_open(&s, CAP_MAIL, "Email/set");
            jw_kstr(&s.w, "ifInState", json_str(jmap_req_result(&q, g, "Email/get"), "state"));
            jw_key(&s.w, "update");
            jw_obj(&s.w);
            const Op whole = {.type = OP_BOXES, .add = &trash, .n_add = 1, .remove = (char *[]){(char *)id}, .n_remove = 1}, copy = {.type = OP_BOXES, .remove = (char *[]){(char *)id}, .n_remove = 1};
            for (const Json *i = letters->child; i; i = i->next) {
                if (!json_str(i, "id")) continue;
                const Json *in = json_get(i, "mailboxIds");
                const Op *out = in && in->len > 1 ? &copy : &whole;
                jw_key(&s.w, json_str(i, "id"));
                char *all = whole_only(out) ? whole_of(in, out) : NULL;
                jw_obj(&s.w); if (all) { jw_key(&s.w, "mailboxIds"); jw_raw(&s.w, all); } else put_changes(&s, out); jw_end_obj(&s.w);
                free(all);
            }
            jw_end_obj(&s.w);
            jmap_req_close(&s);
            n = jmap_call(a, &s);
            if (!json_get(jmap_req_result(&s, c, "Email/set"), "updated") && !str_eq(jmap_req_error(&s, c), "stateMismatch")) left = 0; // else somebody was faster: it is asked again
            jmap_req_free(&s);
        }
        jmap_req_free(&q);
        if (!left) break;
    }
    free(trash);
    return n;
}
static Net run_box(Acc *a, Rec *r) { // OP_BOX_SET, OP_BOX_DEL
    char why[ERR_TEXT], bad[128];
    bool passing;
    jmap_refs_in(a, r);
    const char *id = r->op->n ? r->op->jids[0] : "#";
    if (*id == '#') { jmap_rec_failed(a, r, tr("This mailbox could not be made on the server.")); return NET_OK; }
    bool set = r->op->type == OP_BOX_SET;
    const bool good = !set && str_eq(r->op->kind, FOR_GOOD); // then the server deletes what lies nowhere else, in one step, or refuses
    Net n = set_one(a, CAP_MAIL, "Mailbox", set ? "update" : "destroy", id, r->op->json, good ? "onDestroyRemoveEmails" : NULL, NULL, why, &passing, bad);
    if (good) a->want |= 1u << T_EMAIL;
    if (n == NET_REFUSED && !set && !good && str_eq(bad, "mailboxHasEmail")) {
        if ((n = empty_box(a, id, why)) == NET_OK) n = set_one(a, CAP_MAIL, "Mailbox", "destroy", id, NULL, NULL, NULL, why, &passing, bad);
        a->want |= 1u << T_EMAIL;
    }
    if (n == NET_REFUSED && str_eq(bad, "notFound")) n = NET_OK; // gone already
    if (n == NET_OK) { if (set) object_changed(a, T_BOX, id, r->op->json, false); else object_erased(a, T_BOX, id); }
    return conclude(a, r, n, why, passing, T_BOX);
}

// ── Events, contacts, identities ────────────────────────────────
static const struct { const char *kind; Type t; } KINDS[] = {{"CalendarEvent", T_EVENT}, {"Calendar", T_CALENDAR}, {"ContactCard", T_CONTACT}, {"Identity", T_IDENTITY}};
static int kind_type(const char *kind) {
    for (int i = 0; i < COUNT(KINDS); i++) if (str_eq(KINDS[i].kind, kind)) return KINDS[i].t;
    return -1;
}
static char *text_of(const Json *j) { Buf b = {0}; json_write(j, &b); return b.p; }
static const Json *kept_here(Acc *a, Arena *arena, Type t, const char *id) { // NULL: we have none
    char key[600];
    Buf b = {0};
    snprintf(key, sizeof key, "%c%.590s", JMAP_TYPES[t].prefix, id);
    const Json *j = jmap_db_get(a->store, key, &b) ? json_parse(arena, b.p, b.n) : NULL;
    buf_free(&b);
    return j;
}
static Net object_now(Acc *a, Arena *arena, Type t, const char *id, const char *props, const Json **o) { // as the server has it at this moment; *o NULL: there is none. NET_REFUSED: it does not say
    Req q;
    char m[64];
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, JMAP_TYPES[t].cap, JMAP_TYPES[t].name, &id, 1, props);
    snprintf(m, sizeof m, "%s/get", JMAP_TYPES[t].name);
    Net n = jmap_call(a, &q);
    const Json *res = n == NET_OK ? jmap_req_result(&q, c, m) : NULL, *there = json_path(res, "list/0");
    *o = NULL;
    if (n == NET_OK && !there && !jmap_said_gone(res, id)) n = NET_REFUSED;
    if (there) { // the answer goes, so the text is read again
        char *text = text_of(there);
        *o = json_parse(arena, arena_strndup(arena, text, strlen(text)), strlen(text));
        free(text);
    }
    jmap_req_free(&q);
    return n;
}
const Json *jmap_stored(Acc *a, Arena *arena, Type t, const char *id) { // as the server last told it
    const Json *j = kept_here(a, arena, t, id);
    if (!j) object_now(a, arena, t, id, NULL, &j);
    return j;
}
static bool has_path(const Json *j) {
    for (const Json *p = j ? j->child : NULL; p; p = p->next) if (strchr(p->key, '/')) return true;
    return false;
}
static char *prepare(Acc *a, Arena *arena, Type t, const char *id, const char *json, bool make, bool told, Net *net) { // the json of OP_PUT as the server wants it; id NULL: its paths are known to lead somewhere. told: guests hear of it. *net: why there is none, NET_OK: it cannot be read
    const Json *j = json_parse(arena, json, strlen(json));
    *net = NET_OK;
    if (!j || j->type != J_OBJ) return NULL;
    const Json *was = make || !id ? NULL : kept_here(a, arena, t, id), *days = t == T_EVENT ? json_get(was, "recurrenceOverrides") : NULL;
    if (!make && id && (has_path(j) || (days && days->len))) {
        // An order may have waited for days without a line, and another computer has been at the same card: a path that leads to what is no longer there is refused, and with it all that the
        // person has written. So it is asked for now (864, 948). Nor is anything sent when it is not known what is there: a path would be taken for the first of its kind, and all others would go
        const Json *now = NULL;
        if ((*net = object_now(a, arena, t, id, NULL, &now)) != NET_OK) return NULL;
        if (now) j = t == T_CONTACT ? jmap_card_fitted(arena, was, now, j) : jmap_event_fitted(arena, was, now, j);
        if (now && told && t == T_EVENT) j = jmap_days_stay(arena, now, j);
        if (now && t == T_EVENT) j = jmap_days_whole(arena, now, j, told);
    }
    if (make && told && t == T_EVENT) j = jmap_days_whole(arena, NULL, j, true);
    if (make) { // it has to lie somewhere
        const char *in = t == T_EVENT ? "calendarIds" : t == T_CONTACT ? "addressBookIds" : NULL;
        const Json *has = in ? json_get(j, in) : NULL;
        char *home = in && (!has || !has->len) ? jmap_ref_find(a, t == T_EVENT ? "#calendar" : "#book") : NULL;
        if (home) {
            Buf b = {0};
            JW w = {0};
            jw_obj(&w); jw_key(&w, in); jw_obj(&w); jw_kbool(&w, home, true); jw_end_obj(&w); jw_end_obj(&w);
            j = jmap_json_patched(arena, j, json_parse(arena, w.b.p, w.b.n));
            buf_free(&w.b);
            buf_free(&b);
            free(home);
        }
    }
    const Json *members = t == T_CONTACT ? json_get(j, "members") : NULL;
    if (members && members->type == J_OBJ) // ids to uids
        for (Json *x = members->child; x; x = x->next) {
            const char *uid = jmap_map_get(&a->uids, x->key);
            if (!uid && jmap_set_has(&a->known[t], x->key)) uid = json_str(jmap_stored(a, arena, T_CONTACT, x->key), "uid"); // what is no id of the server's is a uid already
            if (uid) x->key = arena_strndup(arena, uid, strlen(uid));
        }
    if (t == T_EVENT && a->old_calendar) {
        JW w = {0};
        jmap_event_old_style(arena, j, &w);
        return w.b.p;
    }
    return text_of(j);
}
// The new server has it: only now the old one may go. That order is written down together with the news that this op is
// done, so no crash can lose either
static void moved_on(Acc *a, Rec *r) {
    Op *o = r->op, *del = op_new(OP_DEL, o->from);
    char key[60], mine[60], ref[16];
    snprintf(ref, sizeof ref, "#%d", o->temp);
    del->kind = xstrdup(o->kind);
    del->quiet = true;
    op_word(del, &del->jids, &del->n, o->from_jid);
    Rec d = {.op = del, .own = true, .made = time(NULL), .key = jmap_key_now()};
    memcpy(d.whose, r->from_whose, sizeof d.whose); // it goes into the queue of the other one
    Buf b = {0};
    jmap_rec_write(&d, &b);
    snprintf(key, sizeof key, "op/%d/%llu", o->from, (unsigned long long)d.key);
    key_of(a, r, mine);
    pthread_mutex_lock(&a->mu);
    bool back = false; // has it been called off just now?
    for (int i = 0; i < a->incoming.n; i++) { const Op *x = a->incoming.v[i]->op; back |= x->type == OP_DEL && x->back && x->n && str_eq(x->jids[0], ref) && str_eq(x->kind, o->kind); }
    if (!back) {
        jmap_db_put(jmap_ops_db(), key, b.p, b.n);
        jmap_db_del(jmap_ops_db(), mine);
        jmap_db_commit(jmap_ops_db(), false);
        vec_push(&a->moved, ((Moved){o->temp, o->from, d.key, xstrdup(b.p), 0}));
    }
    pthread_mutex_unlock(&a->mu);
    if (!back) jmap_post_send(jmap_post_new(a, jmap_run_moved));
    buf_free(&b);
    op_free(del);
}
// It came here with a sync before we could ask whether our try got through. Made after it, it is ours; else it was here before
static bool made_since(Acc *a, const char *kind, Cap cap, const char *since, const char *id) {
    char m[64];
    Req q;
    bool yes = false;
    if (!since) return false;
    snprintf(m, sizeof m, "%s/changes", kind);
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, cap, m);
    jw_kstr(&q.w, "sinceState", since);
    jmap_req_close(&q);
    if (jmap_call(a, &q) == NET_OK) {
        const Json *l = json_get(jmap_req_result(&q, c, m), "created");
        for (const Json *x = l ? l->child : NULL; x; x = x->next) yes |= x->type == J_STR && str_eq(x->str, id);
    }
    jmap_req_free(&q);
    return yes;
}
// Calendars and identities have no uid. One of the same name (and address) that was not there before our first try is ours
static Net made_before(Acc *a, Rec *r, int t, const Json *want, char **made, char why[ERR_TEXT], bool *passing) {
    char m[64];
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, JMAP_TYPES[t].cap, JMAP_TYPES[t].name, NULL, 0, NULL);
    snprintf(m, sizeof m, "%s/get", JMAP_TYPES[t].name);
    Net n = jmap_call(a, &q);
    const Json *list = json_get(jmap_req_result(&q, c, m), "list");
    if (n != NET_OK) memcpy(why, q.err, ERR_TEXT);
    if (n == NET_OK && !list) n = NET_REFUSED, *passing = true, snprintf(why, ERR_TEXT, "%s", tr("The server has a problem. Fosta tries again soon.")); // not knowing is no reason to make another one. Some times, then it is said: letters wait behind it
    for (const Json *x = list ? list->child : NULL; x && !*made; x = x->next) {
        bool was = !json_str(x, "id") || !str_eq(json_str(x, "name"), json_str(want, "name")) || (t == T_IDENTITY && !str_eq(json_str(x, "email"), json_str(want, "email")));
        for (int i = 0; i < r->before.n; i++) was |= str_eq(r->before.v[i], json_str(x, "id"));
        if (!was) *made = xstrdup(json_str(x, "id"));
    }
    jmap_req_free(&q);
    return n;
}
static bool same_place(const Json *list, const char *id, const char *uid, const Json *want) { // does this event lie in the calendar into which it was to be put?
    const Json *e = list ? list->child : NULL, *there = json_get(want, "calendarIds");
    while (e && !str_eq(json_str(e, "id"), id)) e = e->next;
    if (!e || !str_eq(json_str(e, "uid"), uid)) return false;
    for (const Json *c = there ? there->child : NULL; c; c = c->next) if (json_bool(json_get(e, "calendarIds"), c->key, false)) return true;
    return false;
}
static char *event_files_inside(Acc *a, char *json);
static void files_keep(Acc *a, Type t, const char *id);
static char *event_numbered(Acc *a, Rec *r, char *json);
// One object made (made: its id) or changed
static Net put_object(Acc *a, Rec *r, int t, const char *src, bool make, char **made_, char why[ERR_TEXT], bool *passing_) {
    Op *o = r->op;
    char bad[128], *made = NULL;
    bool passing = false;
    Net n = NET_REFUSED;
    bool before = a->old_calendar;
    // Of an earlier run, and nothing says that it was tried: the power may have taken that note. Its uid is asked for first, or an event would be made twice, and its guests
    // invited twice. What has that uid is ours where it was invented here for this one. An event from a file or an invitation has brought its own, and somebody else may have it: taken
    // for ours the original would be changed, or deleted, with the copy (674). What moves here has kept its uid (run_move)
    const bool unsure = make && r->late && !r->tried && !o->from, invented = o->fresh || t != T_EVENT;
    for (int pass = 0; pass < 2; pass++) {
        Arena arena = {0};
        const Json *uid = NULL;
        Net told;
        char *json = prepare(a, &arena, (Type)t, make ? NULL : o->jids[0], src, make, !o->quiet && !o->from, &told);
        if (!json) { arena_free(&arena); if (told != NET_OK) n = told, passing = told == NET_REFUSED; snprintf(why, ERR_TEXT, "%s", told != NET_OK ? tr("The server gave no answer to this.") : tr("This cannot be read.")); break; }
        bool nameless_kind = t == T_CALENDAR || t == T_IDENTITY;
        if (make && r->tried && nameless_kind) {
            n = made_before(a, r, t, json_parse(&arena, json, strlen(json)), &made, why, &passing);
            if (made || n != NET_OK) { free(json); arena_free(&arena); break; }
        } else if (make && (r->tried || unsure)) { // did an earlier try get through?
            uid = json_get(json_parse(&arena, json, strlen(json)), "uid");
            Req q;
            char m[64];
            snprintf(m, sizeof m, "%s/query", o->kind);
            jmap_req_start(&q, a->ses);
            const Json *in = NULL;
            if (uid && uid->type == J_STR) {
                int c = jmap_req_open(&q, JMAP_TYPES[t].cap, m);
                jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "uid", uid->str); jw_end_obj(&q.w);
                jmap_req_close(&q);
                int g = -1;
                if (unsure && !invented) {
                    snprintf(m, sizeof m, "%s/get", o->kind);
                    g = jmap_req_open(&q, JMAP_TYPES[t].cap, m);
                    snprintf(m, sizeof m, "%s/query", o->kind);
                    jmap_req_ref(&q, "#ids", c, m, "/ids");
                    jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"uid\",\"calendarIds\"]");
                    jmap_req_close(&q);
                }
                n = jmap_call(a, &q);
                const Json *ids = json_get(jmap_req_result(&q, c, m), "ids"); // one that was here before is not what we made
                if (g >= 0) {
                    snprintf(m, sizeof m, "%s/get", o->kind);
                    in = json_get(jmap_req_result(&q, g, m), "list");
                }
                const int silent = ids ? g : c;
                const char *no = silent < 0 ? NULL : jmap_req_error(&q, silent); // one that cannot look for a uid says so each time: then it is made, as if nothing had been found
                if (n == NET_OK && (!ids || (g >= 0 && !in)) && (!no || jmap_is_passing(no))) { // not knowing is no reason to make a second one, nor to take somebody's. Tried again as after any passing refusal, then it is said: letters wait behind it (824)
                    snprintf(why, ERR_TEXT, "%s", jmap_req_error_text(&q, silent) ? jmap_req_error_text(&q, silent) : tr("The server has a problem. Fosta tries again soon."));
                    jmap_req_free(&q);
                    free(json); arena_free(&arena);
                    *made_ = NULL, *passing_ = true;
                    return NET_REFUSED;
                }
                for (const Json *id = ids ? ids->child : NULL; id && !made; id = id->next) if (id->type == J_STR && (unsure ? invented || same_place(in, id->str, uid->str, json_parse(&arena, json, strlen(json))) : !jmap_set_has(&a->known[t], id->str) || made_since(a, o->kind, JMAP_TYPES[t].cap, r->since, id->str))) made = xstrdup(id->str);
            }
            jmap_req_free(&q);
            if (made || (n != NET_OK && n != NET_REFUSED)) { free(json); arena_free(&arena); break; }
        }
        if (make && !r->tried) { r->tried = true; free(r->since); r->since = a->state[t] ? xstrdup(a->state[t]) : NULL;
            const Set *k = &a->known[t];
            for (u32 i = 0; nameless_kind && i < k->cap; i++) if (jmap_set_at(k, i)) jmap_strs_add(&r->before, jmap_set_at(k, i));
            jmap_rec_save(a, r);
            if (nameless_kind) mail_to_disk(); // it has no uid by which it could be found again: without this note it would be made twice after a power cut. Calendars and addresses are made one at a time
        }
        if (!make && t == T_EVENT && strstr(json, "\"excluded\":true")) files_keep(a, T_EVENT, o->jids[0]); // a day that is deleted takes its files with it
        if (t == T_EVENT && !o->from && strstr(json, "\"blobId\"")) json = event_files_inside(a, json);
        if (make && t == T_EVENT) json = event_numbered(a, r, json);
        n = set_one(a, JMAP_TYPES[t].cap, o->kind, make ? "create" : "update", make ? "x" : o->jids[0], json, t == T_EVENT && !o->from && !o->quiet ? "sendSchedulingMessages" : NULL, make ? &made : NULL, why, &passing, bad);
        free(json);
        arena_free(&arena);
        bool dialect = str_starts(bad, "recurrenceRule") || str_starts(bad, "participants") || str_starts(bad, "organizerCalendarAddress");
        if (n != NET_REFUSED || t != T_EVENT || !dialect || pass) break;
        a->old_calendar = !a->old_calendar; // it speaks the other edition of JSCalendar
    }
    if (n != NET_OK) a->old_calendar = before;
    *made_ = made;
    *passing_ = passing;
    return made ? NET_OK : n;
}

// ── What moves here with its files ──────────────────────────────
// Links of events and pictures of contacts, those of the changed days too. They may lie on the old server (blobId), in the
// object itself (data:), or on the web
typedef void (*FileFn)(Arena *a, Json *file, bool contact, void *user);
static void each_file(Arena *a, Json *o, FileFn fn, void *user) {
    static const char *const IN[] = {"links", "media"};
    for (int i = 0; i < 2; i++) { const Json *l = json_get(o, IN[i]); for (Json *f = l && l->type == J_OBJ ? l->child : NULL; f; f = f->next) if (f->type == J_OBJ) fn(a, f, i || json_str(f, "uri"), user); }
    for (Json *f = o->child; f; f = f->next) // of a changed day, as a path: "links/c": {...}, in Stalwart 1
        for (int i = 0; i < 2 && f->type == J_OBJ; i++) { size_t n = strlen(IN[i]); if (f->key && !strncmp(f->key, IN[i], n) && f->key[n] == '/' && !strchr(f->key + n + 1, '/')) fn(a, f, i || json_str(f, "uri"), user); }
    const Json *days = json_get(o, "recurrenceOverrides");
    for (Json *d = days && days->type == J_OBJ ? days->child : NULL; d; d = d->next) if (d->type == J_OBJ) each_file(a, d, fn, user); // a day has no days
}
static void file_note(Arena *a, Json *f, bool contact, void *user) {
    Rec *r = user;
    const char *blob = json_str(f, "blobId"), *name = json_str(f, contact ? "label" : "title"), *type = json_str(f, contact ? "mediaType" : "contentType");
    (void)a;
    for (int i = 0; blob && i < r->along.n; i++) if (str_eq(r->along.v[i].blob, blob)) return;
    if (blob) vec_push(&r->along, ((Along){.blob = xstrdup(blob), .name = xstrdup(name ? name : "file"), .type = xstrdup(type ? type : "application/octet-stream")}));
}
static void arrivals(Acc *a) {
    Vec(Arrived) all = {0};
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->arrived.n; i++) vec_push(&all, a->arrived.v[i]);
    a->arrived.n = 0;
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < all.n; i++) {
        Arrived *x = &all.v[i];
        for (int k = 0; k < a->ops.n; k++) {
            Rec *r = a->ops.v[k];
            if (r->uid != x->uid) continue;
            if (r->op->type == OP_BRING) { jmap_bring_told(a, r, x); break; }
            for (int f = 0; f < r->along.n; f++) {
                Along *w = &r->along.v[f];
                if (!str_eq(w->blob, x->blob) || w->here) continue;
                if (x->err) { free(r->bad); r->bad = xstrdup(x->err); r->refused++; r->again = time(NULL) + 2; } // asked twice more: it may only be busy
                else { w->data = x->data; x->data = (Buf){0}; w->here = true; }
            }
            bool whole = true;
            for (int f = 0; f < r->along.n; f++) whole &= r->along.v[f].here;
            if (whole) r->again = 0;
        }
        free(x->blob); free(x->err); free(x->jid); free(x->account); free(x->json); buf_free(&x->data);
    }
    vec_free(&all);
}
// Are the files of the old account here? NET_LATER: they are on their way, and this op waits
static Net files_here(Acc *a, Rec *r, char why[ERR_TEXT]) {
    Arena arena = {0};
    Json *o = json_parse(&arena, r->op->json, strlen(r->op->json));
    if (!r->along.n && o) each_file(&arena, o, file_note, r);
    arena_free(&arena);
    int missing = 0;
    for (int i = 0; i < r->along.n; i++) missing += !r->along.v[i].here;
    if (!missing) return NET_OK;
    if (r->refused >= 3) { log_msg("ops: a file that is to move cannot be read: %s", r->bad ? r->bad : ""); snprintf(why, ERR_TEXT, "%s", tr("they cannot be read on the old server just now")); return NET_REFUSED; }
    Post *p = jmap_post_new(a, jmap_run_fetch);
    p->uid = r->uid;
    p->num = r->op->from;
    p->ids = arena_alloc(&p->arena, (size_t)missing * 3 * sizeof *p->ids);
    for (int i = 0; i < r->along.n; i++) {
        const Along *f = &r->along.v[i];
        if (f->here) continue;
        const char *say[] = {f->blob, f->name, f->type};
        for (int k = 0; k < 3; k++) p->ids[p->n++] = arena_strndup(&p->arena, say[k], strlen(say[k]));
    }
    jmap_post_send(p);
    r->again = time(NULL) + MIN(20 * (1 + r->asked), 300); // until they are here, or to ask again
    r->asked++;
    return NET_LATER;
}
typedef struct { Acc *a; Rec *r; bool inside; Net n; char *why; } Placing;
static char *data_uri(Arena *a, const char *type, const Buf *data) {
    Buf b = {0};
    buf_fmt(&b, "data:%s;base64,", type);
    base64_encode(data->p, data->n, false, &b);
    char *s = arena_strndup(a, b.p, b.n);
    buf_free(&b);
    return s;
}
static void file_place(Arena *a, Json *f, bool contact, void *user) { // the old server's name for it becomes one of the new server's, or the bytes themselves
    Placing *p = user;
    const char *blob = json_str(f, "blobId");
    if (!blob || p->n != NET_OK) return;
    for (int i = 0; i < p->r->along.n; i++) {
        Along *w = &p->r->along.v[i];
        if (!str_eq(w->blob, blob)) continue;
        char *id = NULL;
        if (p->inside) id = data_uri(a, w->type, &w->data);
        else {
            char *up = NULL;
            p->n = jmap_upload_bytes(p->a, p->a->http, w->data.p, w->data.n, w->type, NULL, NULL, &up, p->why);
            if (up) id = arena_strndup(a, up, strlen(up));
            free(up);
        }
        for (Json *x = f->child; x && id; x = x->next) if (str_eq(x->key, "blobId")) { x->str = id; x->len = (int)strlen(id); if (p->inside) x->key = contact ? "uri" : "href"; }
        return;
    }
}
// The bytes of a file as this account has it; false: it has none, or they cannot be read (n says why)
static bool file_bytes(Acc *a, const Json *f, bool contact, Buf *out, Net *n) {
    const char *blob = json_str(f, "blobId"), *uri = json_str(f, contact ? "uri" : "href"), *b64 = str_istarts(uri, "data:") ? strstr(uri, ";base64,") : NULL;
    char err[ERR_TEXT] = "";
    if (b64) return base64_decode(b64 + 8, strlen(b64 + 8), out);
    if (uri) { buf_str(out, uri); return true; } // somewhere on the web: the address is all there is
    if (!blob) return false;
    Session *s = jmap_acc_session(a);
    jmap_session_drop(s);
    if (!s) { *n = NET_OFFLINE; return false; }
    return jmap_download(a, a->http, blob, "file", "application/octet-stream", out, err);
}
typedef struct { Acc *a; Rec *r; const Json *here; Net n; int lost; const Buf *want; bool found; } Looking;
static void file_same(Arena *a, Json *f, bool contact, void *user) {
    Looking *l = user;
    Buf b = {0};
    (void)a;
    if (!l->found && l->n == NET_OK && file_bytes(l->a, f, contact, &b, &l->n)) l->found = b.n == l->want->n && (!b.n || !memcmp(b.p, l->want->p, b.n));
    buf_free(&b);
}
static void file_look(Arena *a, Json *f, bool contact, void *user) { // one of the old ones: is it among the new?
    Looking *l = user;
    const char *blob = json_str(f, "blobId");
    Buf own = {0};
    const Buf *want = NULL;
    for (int i = 0; blob && i < l->r->along.n; i++) if (str_eq(l->r->along.v[i].blob, blob)) want = &l->r->along.v[i].data;
    if (!want && file_bytes(l->a, f, contact, &own, &l->n)) want = &own;
    if (want) {
        l->want = want;
        l->found = false;
        each_file(a, (Json *)l->here, file_same, l);
        l->lost += !l->found;
    }
    buf_free(&own);
}
// Has the new server kept every one of its files? Some take the object and drop what they do not know without a word
static Net files_kept(Acc *a, Rec *r, int t, const char *made, bool *all, bool *given) { // given: false: it does not give back what it has taken
    Arena arena = {0};
    char m[64];
    Json *was = json_parse(&arena, r->op->json, strlen(r->op->json));
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, JMAP_TYPES[t].cap, r->op->kind, &made, 1, NULL);
    snprintf(m, sizeof m, "%s/get", r->op->kind);
    Net n = jmap_call(a, &q);
    const Json *now = json_path(jmap_req_result(&q, c, m), "list/0");
    Looking l = {.a = a, .r = r, .here = now, .n = NET_OK};
    *given = n != NET_OK || now;
    if (n == NET_OK && now && was) { each_file(&arena, was, file_look, &l); n = l.n; }
    *all = *given && !l.lost;
    jmap_req_free(&q);
    arena_free(&arena);
    return n;
}
static bool any_file(const char *json) { return strstr(json, "\"links\"") || strstr(json, "\"media\""); }
// Made here, looked at, and only then the old one may go
static Net run_move(Acc *a, Rec *r, int t) {
    Op *o = r->op;
    char why[ERR_TEXT] = "", said[ERR_TEXT], again[128], *made = NULL;
    bool passing = false, files = any_file(o->json), all = true;
    Net n = files ? files_here(a, r, why) : NET_OK;
    if (n == NET_LATER) return NET_OK; // it stays in the queue
    for (int inside = 0; inside < 2 && n == NET_OK && !made; inside++) {
        Arena arena = {0};
        Placing p = {a, r, inside, NET_OK, why};
        Json *j = files ? json_parse(&arena, o->json, strlen(o->json)) : NULL;
        if (j) each_file(&arena, j, file_place, &p);
        char *json = j && p.n == NET_OK ? text_of(j) : NULL;
        arena_free(&arena);
        n = p.n;
        if (n == NET_OK) n = put_object(a, r, t, json ? json : o->json, true, &made, why, &passing);
        free(json);
        bool other_way = !inside && r->along.n; // the server may take the bytes inside of it
        if (n == NET_OK && made && files) {
            bool given;
            n = files_kept(a, r, t, made, &all, &given);
            if (n != NET_OK) { free(made); return n; } // it is there and is found again by its uid
            if (!given && r->tries < 5) { free(made); return conclude(a, r, NET_REFUSED, why, true, (Type)t); } // asked some times more, and no longer: everything else of this account waits behind it (914)
            if (!all) {
                n = set_one(a, JMAP_TYPES[t].cap, o->kind, "destroy", made, NULL, NULL, NULL, why, &passing, again);
                if (n == NET_REFUSED && str_eq(again, "notFound")) n = NET_OK;
                free(made);
                made = NULL;
                if (n != NET_OK && n != NET_REFUSED) return n;
                if (n == NET_REFUSED) other_way = false; // not even that: no second one beside it
                r->tried = false;
                jmap_rec_save(a, r);
                snprintf(why, sizeof why, "%s", tr("the other server does not keep them"));
                n = other_way ? NET_OK : NET_REFUSED;
            }
        } else if (n == NET_REFUSED && other_way && !passing) {
            r->tried = false;
            n = NET_OK;
        }
    }
    if (made) {
        object_changed(a, (Type)t, made, o->json, true);
        jmap_db_commit(a->store, false);
        jmap_post_made(a, o->kind, o->temp, made);
        moved_on(a, r);
        free(made);
        return conclude(a, r, NET_OK, why, false, (Type)t);
    }
    if (n == NET_OK) n = NET_REFUSED;
    if (files && n == NET_REFUSED) {
        snprintf(said, sizeof said, tr("Its files could not be brought along, so it stays where it was: %.400s"), CLIP(why, 400));
        return conclude(a, r, n, said, passing, (Type)t);
    }
    return conclude(a, r, n, why, passing, (Type)t);
}
// ── The photo of a contact ──────────────────────────────────────
// The order has the file in it, and so it goes into the card: every Stalwart takes that (0.15 knows no other way, and drops the old
// photo as well when it is given the name of a file). A server that does not may take it as a file of its own; and if it takes it in
// no way, the rest of the contact is saved without, and the person is told
typedef enum { PHOTO_INSIDE, PHOTO_FILE, PHOTO_WITHOUT, PHOTO_WAYS } PhotoWay;
static Json *json_new(Arena *a, JType t, const char *key, const char *s) {
    Json *j = arena_alloc(a, sizeof *j);
    *j = (Json){.type = t, .key = (char *)key};
    if (s) j->str = arena_strndup(a, s, strlen(s)), j->len = (int)strlen(s);
    return j;
}
static void json_push(Json *o, Json *x) { // x is ours alone
    Json **tail = &o->child;
    while (*tail) tail = &(*tail)->next;
    x->next = NULL;
    *tail = x;
    o->len++;
}
static Json *json_same(Arena *a, const Json *j) { Json *c = arena_alloc(a, sizeof *c); *c = *j; c->next = NULL; return c; }
static Net photo_up(Acc *a, Arena *arena, const Json *photo, Json **out, char why[ERR_TEXT]) { // the same entry, with the server's name for the file in place of the file
    const char *b64 = strstr(json_str(photo, "uri"), ";base64,"), *type = json_str(photo, "mediaType");
    Buf file = {0};
    char *blob = NULL;
    if (!b64 || !base64_decode(b64 + 8, strlen(b64 + 8), &file)) { snprintf(why, ERR_TEXT, "%s", tr("This cannot be read.")); buf_free(&file); return NET_REFUSED; }
    Net n = jmap_upload_bytes(a, a->http, file.p, file.n, type, NULL, NULL, &blob, why);
    if (n == NET_OK && blob) {
        jmap_photo_keep(a, blob, &file);
        *out = json_new(arena, J_OBJ, NULL, NULL);
        for (const Json *x = photo->child; x; x = x->next) json_push(*out, str_eq(x->key, "uri") ? json_new(arena, J_STR, "blobId", blob) : json_same(arena, x));
    }
    free(blob);
    buf_free(&file);
    return n;
}
static Net card_media(Acc *a, Arena *arena, const char *jid, const Json **card) { return object_now(a, arena, T_CONTACT, jid, "[\"id\",\"media\"]", card); } // {"media": ...}
static bool same_file(Acc *a, const Json *x, const Json *y, Net *n) {
    Buf p = {0}, q = {0};
    bool same = file_bytes(a, x, true, &p, n) && file_bytes(a, y, true, &q, n) && p.n == q.n && !memcmp(p.p, q.p, p.n);
    buf_free(&p); buf_free(&q);
    return same;
}
static void file_keep(Arena *arena, Json *f, bool contact, void *user) {
    Acc *a = user;
    const char *blob = json_str(f, "blobId");
    Buf file = {0};
    Net n = NET_OK;
    (void)arena;
    if (blob && strlen(blob) < JMAP_SRC && !jmap_photo_kept(a, blob, &file) && file_bytes(a, f, contact, &file, &n) && file.n) jmap_photo_keep(a, blob, &file);
    buf_free(&file);
}
// With a card or an event the server throws its files away (1.3.2 at once). So they are fetched before it is deleted, and when it comes back they go
// into it: Undo brings back all of it
static void files_keep(Acc *a, Type t, const char *id) {
    Arena arena = {0};
    char key[600];
    Buf b = {0};
    snprintf(key, sizeof key, "%c%.590s", JMAP_TYPES[t].prefix, id);
    Json *o = jmap_db_get(a->store, key, &b) ? json_parse(&arena, b.p, b.n) : NULL;
    if (o) each_file(&arena, o, file_keep, a);
    buf_free(&b);
    arena_free(&arena);
}
// An event that comes back has the names that its files had: the server knows them no more, and would refuse the whole event. The bytes that were kept go
// into it instead; a file that could not be fetched before the end is left out
static void links_inside(Acc *a, Arena *arena, Json *o) {
    for (Json *l = o->child; l; l = l->next) {
        if (l->type == J_OBJ && str_starts(l->key, "recurrenceOverrides/") && !strchr(l->key + strlen("recurrenceOverrides/"), '/')) links_inside(a, arena, l); // one day, in an order for its series
        if (str_eq(l->key, "recurrenceOverrides") && l->type == J_OBJ) { for (Json *d = l->child; d; d = d->next) if (d->type == J_OBJ) links_inside(a, arena, d); }
        const bool one = l->key && str_starts(l->key, "links/") && !strchr(l->key + 6, '/');
        if (l->type != J_OBJ || !(one || str_eq(l->key, "links"))) continue;
        for (Json **x = one ? NULL : &l->child, *f = one ? l : l->child; f; f = one ? NULL : *x) {
            const char *blob = f->type == J_OBJ ? json_str(f, "blobId") : NULL, *type = json_str(f, "contentType");
            Buf file = {0};
            const bool here = blob && strlen(blob) < JMAP_SRC && jmap_photo_kept(a, blob, &file);
            for (Json *k = here ? f->child : NULL; k; k = k->next) if (str_eq(k->key, "blobId")) k->key = "href", k->str = data_uri(arena, type ? type : "application/octet-stream", &file), k->len = (int)strlen(k->str);
            buf_free(&file);
            if (one) { if (blob && !here) *f = (Json){.type = J_NULL, .key = f->key, .next = f->next}; }
            else if (blob && !here) *x = f->next, l->len--;
            else x = &f->next;
        }
    }
}
static char *event_files_inside(Acc *a, char *json) { // takes it
    Arena arena = {0};
    Json *o = json_parse(&arena, json, strlen(json));
    if (o && o->type == J_OBJ) links_inside(a, &arena, o), free(json), json = text_of(o);
    arena_free(&arena);
    return json;
}
static const Json *card_files_inside(Acc *a, Arena *arena, const Json *j) {
    const Json *media = json_get(j, "media");
    if (!media || media->type != J_OBJ) return j;
    Json *all = json_new(arena, J_OBJ, "media", NULL), *out = json_new(arena, J_OBJ, NULL, NULL);
    for (const Json *f = media->child; f; f = f->next) {
        const char *blob = json_str(f, "blobId"), *type = json_str(f, "mediaType");
        Buf file = {0}, uri = {0};
        if (blob && strlen(blob) < JMAP_SRC && jmap_photo_kept(a, blob, &file)) {
            if (!type) type = picture_type(file.p, file.n);
            buf_fmt(&uri, "data:%s;base64,", type ? type : "application/octet-stream");
            base64_encode(file.p, file.n, false, &uri);
            Json *entry = json_new(arena, J_OBJ, f->key, NULL);
            for (const Json *x = f->child; x; x = x->next) json_push(entry, str_eq(x->key, "blobId") ? json_new(arena, J_STR, "uri", uri.p) : json_same(arena, x));
            json_push(all, entry);
        } else json_push(all, json_same(arena, f));
        buf_free(&file); buf_free(&uri);
    }
    for (const Json *x = j->child; x; x = x->next) json_push(out, x == media ? all : json_same(arena, x));
    return out;
}
static const Json *card_paths(Acc *a, Arena *arena, const char *id, const Json *now, const Json *j) { // all but the photo, whose way is found below
    const Json *photo = json_get(j, CARD_PHOTO);
    Json *rest = json_new(arena, J_OBJ, NULL, NULL);
    for (const Json *x = j->child; x; x = x->next) if (x != photo) json_push(rest, json_same(arena, x));
    if (now && has_path(rest)) rest = jmap_card_fitted(arena, kept_here(a, arena, T_CONTACT, id), now, rest);
    json_push(rest, json_same(arena, photo));
    return rest;
}
static Net put_contact(Acc *a, Rec *r, char **made, char why[ERR_TEXT], bool *passing) {
    Op *o = r->op;
    Arena arena = {0};
    const bool make = !o->n;
    const Json *j = json_parse(&arena, o->json, strlen(o->json));
    if (make && j && !o->from) j = card_files_inside(a, &arena, j);
    const Json *photo = make ? jmap_card_photo(j) : json_get(j, CARD_PHOTO);
    if (!photo || (make && !json_str(photo, "uri"))) {
        char *whole = make && json_get(j, "media") ? text_of(j) : NULL;
        Net n = put_object(a, r, T_CONTACT, whole ? whole : o->json, make, made, why, passing);
        free(whole);
        const Json *none = json_parse(&arena, "{\"media\":null}", 14);
        if (n == NET_REFUSED && !*passing && make && json_get(j, "media")) { // one that was deleted and comes back: the server may have thrown its files away. Rather without them than not at all
            char *bare = text_of(jmap_json_patched(&arena, j, none));
            n = put_object(a, r, T_CONTACT, bare, make, made, why, passing);
            free(bare);
        }
        arena_free(&arena);
        return n;
    }
    const bool given = photo->type == J_OBJ;
    char refused[ERR_TEXT] = "", bad[128];
    const Json *card = NULL;
    Net n = make ? NET_OK : object_now(a, &arena, T_CONTACT, o->jids[0], NULL, &card);
    if (!make && has_path(j)) j = card_paths(a, &arena, o->jids[0], card, j);
    bool saved = false, others = make; // the rest of the contact; and what else lies in its media
    if (n != NET_OK) *passing = n == NET_REFUSED, snprintf(why, ERR_TEXT, "%s", tr("The server gave no answer to this."));
    for (int way = PHOTO_INSIDE; n == NET_OK && way < PHOTO_WAYS; way++) {
        if (way == PHOTO_WITHOUT && saved) break;
        if (way == PHOTO_FILE && !given) continue;
        Json *want = json_new(&arena, J_OBJ, NULL, NULL), *entry = way == PHOTO_WITHOUT ? NULL : json_same(&arena, photo);
        if (way == PHOTO_FILE && (n = photo_up(a, &arena, photo, &entry, why)) != NET_OK) {
            if (n != NET_REFUSED) break;
            if (!*refused) snprintf(refused, sizeof refused, "%s", why);
            n = NET_OK;
            continue;
        }
        for (const Json *x = j->child; x && !saved; x = x->next) if (!str_eq(x->key, make ? "media" : CARD_PHOTO)) json_push(want, json_same(&arena, x));
        const char *id = *made ? *made : make ? NULL : o->jids[0];
        const Json *has = json_get(card, "media");
        if (entry && (!id || !has || has->type != J_OBJ || !has->len)) {
            Json *media = json_new(&arena, J_OBJ, "media", NULL);
            for (const Json *x = others ? json_get(j, "media")->child : NULL; x; x = x->next) if (x != photo && x->type == J_OBJ) json_push(media, json_same(&arena, x)); // of one that comes back
            entry->key = make ? photo->key : "photo";
            if (given) json_push(media, entry), json_push(want, media);
        } else if (entry) {
            const Json *patch = jmap_photo_patch(&arena, card, entry);
            for (const Json *x = patch->child; x; x = x->next) json_push(want, json_same(&arena, x));
        }
        if (!want->len) { if (way == PHOTO_WITHOUT) n = NET_REFUSED; break; } // it was the photo alone; or there is none to take away
        char *json = text_of(want);
        if (!id) n = put_object(a, r, T_CONTACT, json, true, made, why, passing);
        else {
            char *ready = saved ? xstrdup(json) : prepare(a, &arena, T_CONTACT, NULL, json, false, false, &(Net){0});
            n = set_one(a, CAP_CONTACTS, o->kind, "update", id, ready, NULL, NULL, why, passing, bad);
            free(ready);
        }
        free(json);
        if (n == NET_REFUSED && !*passing && others && json_get(j, "media")->len > 1) { others = false, n = NET_OK, way--; continue; } // once more with the photo alone: the server may not have the others any more
        if (n == NET_REFUSED && !*passing && way != PHOTO_WITHOUT) { if (!*refused) snprintf(refused, sizeof refused, "%s", why); n = NET_OK; continue; }
        if (n != NET_OK || way == PHOTO_WITHOUT) break;
        saved = true;
        *refused = 0;
        char was[JMAP_SRC], is[JMAP_SRC];
        jmap_photo_src(card, was);
        if (!given || (n = card_media(a, &arena, *made ? *made : o->jids[0], &card)) != NET_OK) { if (n == NET_REFUSED) n = NET_OK; break; } // it has taken it, and does not say what it has. Some take the card and drop what they do not know without a word
        const Json *kept = jmap_card_photo(card);
        if (kept && str_eq(json_str(kept, "kind"), "photo") && (!jmap_photo_src(card, is) || !str_eq(was, is) || same_file(a, kept, photo, &n))) break;
        snprintf(refused, sizeof refused, "%s", tr("The server does not keep it."));
    }
    if (*refused && (n == NET_OK || (n == NET_REFUSED && !*passing))) {
        const char *name = json_str(json_get(j, "name"), "full");
        const Json *old = name || make ? NULL : jmap_stored(a, &arena, T_CONTACT, o->jids[0]);
        if (!name) name = json_str(json_get(old, "name"), "full");
        char said[ERR_TEXT];
        snprintf(said, sizeof said, tr("The photo of %.100s could not be saved. %.400s"), CLIP(name && *name ? name : tr("Contact"), 100), CLIP(refused, 400));
        if (n == NET_REFUSED) { if (!*why || !j->len || (j->len == 1 && !make)) snprintf(why, ERR_TEXT, "%s", said); }
        else { // the contact is there, without it: what stands here has to be put right, and the person told
            Json *rest = json_new(&arena, J_OBJ, NULL, NULL);
            for (const Json *x = j->child; x; x = x->next) if (!str_eq(x->key, make ? "media" : CARD_PHOTO)) json_push(rest, json_same(&arena, x));
            free(o->json);
            o->json = text_of(rest);
            Rec *t = xcalloc(1, sizeof *t);
            t->op = op_new(OP_PUT, a->id);
            t->op->kind = xstrdup(o->kind);
            op_word(t->op, &t->op->jids, &t->op->n, *made ? *made : o->jids[0]);
            t->uid = t->key = jmap_key_now();
            t->made = r->made;
            t->refusal = xstrdup(said);
            jmap_refusal_tell(a, t, r);
            jmap_state_forget(a, T_CONTACT);
        }
    }
    arena_free(&arena);
    return n;
}
static bool only_looks(const char *patch) {
    Arena arena = {0};
    const Json *p = json_parse(&arena, patch, strlen(patch));
    bool yes = p && p->type == J_OBJ;
    for (const Json *x = yes ? p->child : NULL; x; x = x->next) yes &= str_eq(x->key, "isVisible") || str_eq(x->key, "color");
    arena_free(&arena);
    return yes;
}
static bool merge_failed(Acc *a, Rec *r) { // it has been told with the first one, and what stands here has to be put right
    if (behind_first(r->op) != FIRST_FAILED) return false;
    drop_op(a, r);
    jmap_state_forget(a, T_CONTACT);
    a->want |= 1u << T_CONTACT;
    return true;
}
// Two were made one without a line, and that was taken back: but the server refused the merge, and so the second one was never deleted there (960). It cannot be made once more, and is the one
// that was meant: else it would stand here twice (1029)
static char *there_already(Acc *a, const char *json) {
    Arena arena = {0};
    const char *uid = json_str(json_parse(&arena, json, strlen(json)), "uid"), *id = NULL;
    const Set *k = &a->known[T_CONTACT];
    for (u32 i = 0; uid && i < k->cap && !id; i++) if (jmap_set_at(k, i) && str_eq(jmap_map_get(&a->uids, jmap_set_at(k, i)), uid)) id = jmap_set_at(k, i);
    char *out = id ? xstrdup(id) : NULL;
    arena_free(&arena);
    return out;
}
// Two letters about one meeting that leave at the same moment overtake each other, and Stalwart puts into the calendar of a guest whichever comes last: one that was called off stands
// there again. So the next change of a meeting waits a little, and nothing about it goes before what was done first (1080)
enum { LETTER_GAP = 4 };
static u64 letter_about(Acc *a, Rec *r) { // which event an order is about, by its uid: one that was deleted comes back under another id. 0: none, or it is not made yet, and the order waits for that
    const Op *o = r->op;
    if (r->about || (o->type != OP_PUT && o->type != OP_DEL) || !str_eq(o->kind, "CalendarEvent")) return r->about;
    Arena arena = {0};
    char *id = o->n ? jmap_ref_find(a, o->jids[0]) : NULL;
    if (id) id[strcspn(id, "/")] = 0;
    const Json *e = id ? kept_here(a, &arena, T_EVENT, id) : !o->n && o->json ? json_parse(&arena, o->json, strlen(o->json)) : NULL;
    const char *uid = json_str(e, "uid") ? json_str(e, "uid") : id;
    if (uid) r->about = hash_str(uid);
    arena_free(&arena);
    free(id);
    return r->about;
}
static void letter_told(Acc *a, const Rec *r, int number) {
    if (!r->about || r->op->quiet) return;
    a->told_of[a->told_at].what = r->about, a->told_of[a->told_at].at = now_s(), a->told_of[a->told_at].number = number;
    a->told_at = (a->told_at + 1) % COUNT(a->told_of);
}
void jmap_called_off(Acc *a, const char *id) { // its guests have heard so under the next number. Made again here, by Redo, it has to come under a higher one, as if we had deleted it ourselves (1104)
    Arena arena = {0};
    const Json *e = kept_here(a, &arena, T_EVENT, id), *who = json_get(e, "participants");
    const char *uid = json_str(e, "uid");
    if (uid && who && who->len) {
        a->told_of[a->told_at].what = hash_str(uid), a->told_of[a->told_at].at = 0, a->told_of[a->told_at].number = (int)CLAMP(json_int(e, "sequence", 0), 0, 1000000000) + 1;
        a->told_at = (a->told_at + 1) % COUNT(a->told_of);
    }
    arena_free(&arena);
}
static char *event_numbered(Acc *a, Rec *r, char *json) { // one that was called off comes back: under a number that is higher than that of the letter which said so, or its guests leave it at that (1083)
    int off = 0;
    for (int i = 0; letter_about(a, r) && i < COUNT(a->told_of); i++) if (a->told_of[i].what == r->about && (a->told_of[i].at > 0 || !r->op->quiet)) off = MAX(off, a->told_of[i].number); // somebody else's meeting has their number
    Arena arena = {0};
    const Json *j = off ? json_parse(&arena, json, strlen(json)) : NULL;
    if (j && json_int(j, "sequence", 0) <= off) {
        char patch[40];
        snprintf(patch, sizeof patch, "{\"sequence\":%d}", off + 1);
        free(json);
        json = text_of(jmap_json_patched(&arena, j, json_parse(&arena, patch, strlen(patch))));
    }
    arena_free(&arena);
    return json;
}
static double letter_gap(Acc *a, Rec *r) { // for how long it waits still
    double left = 0;
    bool any = false;
    for (int i = 0; i < COUNT(a->told_of); i++) any |= a->told_of[i].what && a->told_of[i].at + LETTER_GAP > now_s();
    const u64 about = any ? letter_about(a, r) : 0;
    for (int i = 0; about && !r->op->quiet && i < COUNT(a->told_of); i++) if (a->told_of[i].what == about) left = MAX(left, a->told_of[i].at + LETTER_GAP - now_s());
    for (int i = 0; about && !(left > 0) && i < a->ops.n && a->ops.v[i] != r; i++) if (letter_about(a, a->ops.v[i]) == about) left = .1; // one before it waits
    return left;
}
// Changes of one meeting that have waited together, without a line or for the letter before them, go as one, and its guests get one letter (988). Only what is right whatever comes of it: words
// (the title, the place, the notes) change nobody's answer, so they may go along with one other change, before it or after it. Two that move it, or change who is asked, stay two: together they
// may come to nothing, and somebody whose answer the first one has taken back would not be asked again. Nor a single day, of which each kind of Stalwart tells in its own way
enum { ALONG = 16 };
static bool only_words(const Json *patch) {
    static const char *const WORDS[] = {"calendarIds", "title", "description", "locations"};
    bool all = patch && patch->type == J_OBJ;
    for (const Json *p = all ? patch->child : NULL; p && all; p = p->next) { all = false; for (int i = 0; i < COUNT(WORDS); i++) all |= str_eq(p->key, WORDS[i]); }
    return all;
}
static char *put_together(Acc *a, Rec *r, Rec *with[ALONG], int *n) { // NULL: nothing goes along. What does stays in the queue until all is done
    const Op *o = r->op;
    const bool make = !o->n;
    char it[16], *json = NULL;
    snprintf(it, sizeof it, "#%d", o->temp);
    const char *id = make ? it : o->jids[0];
    int at = 0;
    while (at < a->ops.n && a->ops.v[at] != r) at++;
    Arena arena = {0};
    const Json *mine = json_parse(&arena, o->json, strlen(o->json));
    bool words = make || only_words(mine); // nobody knows of a new one yet
    if (!mine || json_get(mine, "recurrenceOverrides") || strstr(o->json, "\"recurrenceOverrides/") || o->quiet || o->from || (make && (r->tried || r->late))) at = a->ops.n; // one that may be there already is only looked for
    for (int i = at + 1; i < a->ops.n && *n < ALONG; i++) {
        Rec *x = a->ops.v[i];
        const Op *p = x->op;
        const bool same = p->n == 1 && !strncmp(p->jids[0], id, strlen(id)) && (!p->jids[0][strlen(id)] || p->jids[0][strlen(id)] == '/');
        if (!same) { if (letter_about(a, x) && letter_about(a, x) == r->about) break; continue; }
        if (p->type != OP_PUT || !str_eq(p->kind, o->kind) || !str_eq(p->jids[0], id) || p->quiet || x->refusal || !p->json || strstr(p->json, "\"recurrenceOverrides") || strstr(p->json, "\"#")) break;
        const bool plain = only_words(json_parse(&arena, p->json, strlen(p->json)));
        if (!words && !plain) break;
        char *both = make ? object_patched_json(json ? json : o->json, p->json) : patches_joined_json(json ? json : o->json, p->json);
        if (!both) break;
        words = make || (words && plain);
        free(json), json = both;
        with[(*n)++] = x;
    }
    arena_free(&arena);
    return json;
}
static Net run_put(Acc *a, Rec *r) {
    Op *o = r->op;
    if (merge_failed(a, r)) return NET_OK;
    char why[ERR_TEXT] = "", *made = NULL;
    bool passing = false;
    int t = kind_type(o->kind);
    jmap_refs_in(a, r);
    if (t < 0 || !o->json) { jmap_rec_failed(a, r, tr("This cannot be saved on a mail server.")); return NET_OK; }
    bool make = !o->n;
    if (!make && *o->jids[0] == '#') { nameless(a, r, o->jids[0]); return NET_OK; }
    char *slash = !make && t == T_EVENT ? strchr(o->jids[0], '/') : NULL; // a changed occurrence is part of its series
    if (slash) *slash = 0;
    if (make && o->from) return run_move(a, r, t);
    letter_about(a, r);
    Rec *with[ALONG];
    int along = 0;
    char *all = t == T_EVENT ? put_together(a, r, with, &along) : NULL;
    Net n = t == T_CONTACT ? put_contact(a, r, &made, why, &passing) : put_object(a, r, t, all ? all : o->json, make, &made, why, &passing);
    if (all && n == NET_REFUSED && !passing) free(all), all = NULL, along = 0, n = put_object(a, r, t, o->json, make, &made, why, &passing); // one of them is refused, and only that one may be lost
    if (n == NET_REFUSED && !passing && make && t == T_CONTACT && (made = there_already(a, o->json))) n = NET_OK, jmap_state_forget(a, t); // all of them again, as it is there
    else if (n == NET_OK && made) { char it[600]; snprintf(it, sizeof it, "%c/%.590s", JMAP_TYPES[t].prefix, made); jmap_set_add(&a->made, it); }
    if (t == T_CALENDAR && !make && (n == NET_OK || (n == NET_REFUSED && !passing && only_looks(o->json)))) { // somebody else's, for reading only: what it looks like here is nobody else's business
        jmap_calendar_look(a, o->jids[0], o->json, n != NET_OK);
        n = NET_OK;
    }
    if (n == NET_OK) object_changed(a, (Type)t, made ? made : o->jids[0], all ? all : o->json, made);
    if (n == NET_OK) letter_told(a, r, 0);
    if (made) jmap_post_made(a, o->kind, o->temp, made);
    free(made); free(all);
    const Net over = conclude(a, r, n, why, passing, (Type)t);
    for (int i = 0; i < along && n == NET_OK; i++) jmap_rec_done(a, with[i]);
    return over;
}
static Net run_del(Acc *a, Rec *r) {
    Op *o = r->op;
    if (merge_failed(a, r)) return NET_OK;
    char why[ERR_TEXT] = "", bad[128];
    bool passing = false;
    int t = kind_type(o->kind);
    jmap_refs_in(a, r);
    if (t < 0) { jmap_rec_failed(a, r, tr("This cannot be deleted on a mail server.")); return NET_OK; }
    letter_about(a, r);
    int number = 0;
    Net n = NET_OK;
    for (; r->done < o->n; r->done++) {
        const char *id = o->jids[r->done], *slash = t == T_EVENT ? strchr(id, '/') : NULL;
        if (*id == '#' && !jmap_set_has(&a->nothing, id)) { nameless(a, r, id); return NET_OK; }
        if (*id == '#') continue;
        if (slash) { // one occurrence goes back to being like the others
            Arena arena = {0};
            char *master = xstrndup(id, (size_t)(slash - id)), patch[700];
            snprintf(patch, sizeof patch, "{\"recurrenceOverrides/%.500s\":null}", slash + 1);
            char *json = prepare(a, &arena, T_EVENT, master, patch, false, true, &(Net){0});
            n = set_one(a, CAP_CALENDAR, o->kind, "update", master, json ? json : patch, "sendSchedulingMessages", NULL, why, &passing, bad);
            free(json); free(master);
            arena_free(&arena);
        } else if (t == T_CONTACT) {
            if (of_merge(o) && o->json) { // what somebody has written into it since is not in the other one (961)
                Arena arena = {0};
                const Json *now = NULL;
                n = object_now(a, &arena, T_CONTACT, id, NULL, &now);
                const bool news = n == NET_OK && now && jmap_card_news(json_parse(&arena, o->json, strlen(o->json)), now);
                if (n != NET_OK) passing = n == NET_REFUSED, snprintf(why, sizeof why, "%s", tr("The server gave no answer to this."));
                else if (news) {
                    const char *name = json_str(json_get(now, "name"), "full");
                    n = NET_REFUSED;
                    snprintf(why, sizeof why, tr("“%.120s” was changed elsewhere before it was merged, so it stays as well."), CLIP(name && *name ? name : tr("Contact"), 120));
                }
                arena_free(&arena);
                if (n != NET_OK) break;
            }
            files_keep(a, T_CONTACT, id);
            n = set_one(a, CAP_CONTACTS, o->kind, "destroy", id, NULL, NULL, NULL, why, &passing, bad);
        } else {
            if (t == T_EVENT) files_keep(a, T_EVENT, id);
            if (t == T_EVENT && !o->quiet) { // the server has counted on since we last heard of it: every change that went just before this one has a number, too
                Arena arena = {0};
                const Json *now = NULL;
                if (object_now(a, &arena, T_EVENT, id, "[\"id\",\"sequence\"]", &now) == NET_OK && now) number = (int)CLAMP(json_int(now, "sequence", 0), 0, 1000000000) + 1;
                arena_free(&arena);
            }
            n = set_one(a, JMAP_TYPES[t].cap, o->kind, "destroy", id, NULL, t == T_EVENT ? (o->quiet ? NULL : "sendSchedulingMessages") : t == T_CALENDAR ? "onDestroyRemoveEvents" : NULL, NULL, why, &passing, bad);
        }
        if (n == NET_REFUSED && str_eq(bad, "notFound")) n = NET_OK;
        if (n != NET_OK) break;
        if (!slash) { object_erased(a, (Type)t, id); continue; }
        char *master = xstrndup(id, (size_t)(slash - id)), patch[700];
        snprintf(patch, sizeof patch, "{\"recurrenceOverrides/%.500s\":null}", slash + 1);
        object_changed(a, (Type)t, master, patch, false);
        free(master);
    }
    if (n == NET_OK) letter_told(a, r, number);
    return conclude(a, r, n, why, passing, (Type)t);
}
static bool is_named(const char *email, void *user) { return str_ieq(email, user); }
static Net run_answer(Acc *a, Rec *r) { // accept, decline, maybe
    char why[ERR_TEXT], bad[128];
    snprintf(why, sizeof why, "%s", tr("This invitation is no longer in the calendar."));
    bool passing = false;
    jmap_refs_in(a, r);
    const char *id = r->op->n ? r->op->jids[0] : "#", *slash = strchr(id, '/');
    Net n = NET_REFUSED;
    if (*id != '#' && r->op->json) {
        Arena arena = {0};
        char *master = slash ? xstrndup(id, (size_t)(slash - id)) : xstrdup(id);
        const Json *e = jmap_stored(a, &arena, T_EVENT, master);
        char *patch = answer_patch_json(e, slash ? slash + 1 : NULL, json_parse(&arena, r->op->json, strlen(r->op->json)), is_named, r->op->name ? r->op->name : a->login); // it may be another address of ours
        if (e && !patch) snprintf(why, sizeof why, "%s", tr("You are not on the list of guests of this event."));
        if (patch) {
            n = set_one(a, CAP_CALENDAR, "CalendarEvent", "update", master, patch, r->op->quiet ? NULL : "sendSchedulingMessages", NULL, why, &passing, bad);
            if (n == NET_OK) object_changed(a, T_EVENT, master, patch, false);
            free(patch);
        }
        free(master);
        arena_free(&arena);
    }
    return conclude(a, r, n, why, passing, T_EVENT);
}
static Net run_vacation(Acc *a, Rec *r) {
    char why[ERR_TEXT];
    bool passing;
    Net n = set_one(a, CAP_VACATION, "VacationResponse", "update", "singleton", r->op->json ? r->op->json : "{}", NULL, NULL, why, &passing, NULL);
    return conclude(a, r, n, why, passing, T_VACATION);
}
// The script goes only over the one that it was built from (op.parent, see sieve_send). Where another computer or another program has written one since, that goes to the
// model, which joins both and orders anew: this order is over then
static Net run_sieve(Acc *a, Rec *r) {
    const char *text = r->op->json ? r->op->json : "", *name = r->op->name && *r->op->name ? r->op->name : "fosta";
    char why[ERR_TEXT] = "", *blob = NULL;
    bool passing = false, again = true;
    const bool off = !text[strspn(text, " \r\n\t")];
    if (!a->ses->account[CAP_SIEVE]) { jmap_rec_failed(a, r, tr("This server has no rules of its own. Rules work only while Fosta runs.")); return NET_OK; }
    Net n = NET_OK;
    for (int round = 0; again && n == NET_OK; round++) {
        Req q;
        jmap_req_start(&q, a->ses);
        int l = jmap_req_get(&q, CAP_SIEVE, "SieveScript", NULL, 0, NULL);
        n = jmap_call(a, &q);
        const Json *got = jmap_req_result(&q, l, "SieveScript/get"), *list = json_get(got, "list"), *on = NULL;
        char *id = NULL, *state = json_str(got, "state") ? xstrdup(json_str(got, "state")) : NULL, print[20];
        Buf now = {0};
        if (n == NET_OK && !list) {
            const char *t = jmap_req_error(&q, l);
            passing = !t || jmap_is_passing(t);
            snprintf(why, sizeof why, tr("The server refused the rules: %.200s"), CLIP(jmap_req_error_text(&q, l) ? jmap_req_error_text(&q, l) : tr("no reason given"), 200));
            n = NET_REFUSED;
        }
        for (const Json *s = list ? list->child : NULL; s; s = s->next) {
            if (str_eq(json_str(s, "name"), name)) { free(id); id = json_str(s, "id") ? xstrdup(json_str(s, "id")) : NULL; }
            if (json_bool(s, "isActive", false)) on = s;
        }
        if (n == NET_OK && on && json_str(on, "blobId") && !jmap_download(a, a->http, json_str(on, "blobId"), "script.sieve", "application/sieve", &now, why)) passing = true, n = NET_REFUSED;
        jmap_req_free(&q);
        again = false;
        snprintf(print, sizeof print, "%016llx", (unsigned long long)hash_str(now.p ? now.p : ""));
        const bool there = str_eq(now.p ? now.p : "", text), other = !there && !str_eq(print, r->op->parent);
        if (n == NET_OK && other) jmap_local_post(a, "sieve", now.p ? now.p : "");
        if (n != NET_OK || there || other) { free(id); free(state); buf_free(&now); break; } // there: the answer to the last time was lost
        buf_free(&now);
        if (!off && !blob) n = jmap_upload_bytes(a, a->http, text, strlen(text), "application/sieve", NULL, NULL, &blob, why);
        if (n == NET_OK) {
            jmap_req_start(&q, a->ses);
            int c = jmap_req_open(&q, CAP_SIEVE, "SieveScript/set");
            if (state) jw_kstr(&q.w, "ifInState", state);
            if (off) jw_kbool(&q.w, "onSuccessDeactivateScript", true);
            else {
                jw_key(&q.w, id ? "update" : "create"); jw_obj(&q.w); jw_key(&q.w, id ? id : "s"); jw_obj(&q.w);
                if (!id) jw_kstr(&q.w, "name", name);
                jw_kstr(&q.w, "blobId", blob);
                jw_end_obj(&q.w); jw_end_obj(&q.w);
                jw_kstr(&q.w, "onSuccessActivateScript", id ? id : "#s");
            }
            jmap_req_close(&q);
            n = jmap_call(a, &q);
            const Json *res = jmap_req_result(&q, c, "SieveScript/set"), *bad = json_get(res, id ? "notUpdated" : "notCreated");
            const char *t = jmap_req_error(&q, c);
            if (n == NET_OK && !res && str_eq(t, "stateMismatch")) { again = round < 3; n = again ? NET_OK : NET_LATER; } // somebody was faster: look once more
            else if (n == NET_OK && (!res || (bad && bad->len))) {
                passing = !res && (!t || jmap_is_passing(t));
                if (res) jmap_set_error_text(bad->child, why); else snprintf(why, sizeof why, tr("The server refused the rules: %.200s"), CLIP(jmap_req_error_text(&q, c) ? jmap_req_error_text(&q, c) : tr("no reason given"), 200));
                n = NET_REFUSED;
            } else if (n != NET_OK) memcpy(why, q.err, sizeof why);
            jmap_req_free(&q);
        }
        free(id); free(state);
    }
    free(blob);
    return conclude(a, r, n, why, passing, T_SIEVE);
}

// ── All of them ─────────────────────────────────────────────────
atomic_int jmap_settle = 15;
i64 jmap_settling(const Rec *r) {
    i64 left = r->tried_at + jmap_settle - time(NULL);
    return r->op->type == OP_SEND && r->tried && !r->submission && left <= jmap_settle ? MAX(left, 0) : 0;
}
// The session names no account for sending just now, though it did: it is a bad moment of the server, and what asks for "null"
// would be refused for good. The letter waits for the session that names one again (447)
static bool lacking(const Acc *a, const Rec *r) {
    return (r->op->type == OP_SEND || r->op->type == OP_UNSEND) && a->ses && !a->ses->account[CAP_SUBMIT] && a->known[T_IDENTITY].n;
}
static bool waits(Acc *a, Rec *r, bool leaving) { // a letter that can still be taken back, or whose fate is not known yet
    r->held = false;
    if (r->op->type == OP_WITHDRAW || r->op->type == OP_PUT || r->op->type == OP_DRAFT || r->op->type == OP_FILED || r->op->type == OP_UNSEND) if (r->again > time(NULL)) return true;
    for (int i = 0; r->op->n && *r->op->jids[0] == '#' && r->op->type >= OP_PUT && i < a->ops.n && a->ops.v[i] != r; i++) // what is to be done with something that waits for its files
        if (a->ops.v[i]->op->type == OP_PUT && !a->ops.v[i]->op->n && a->ops.v[i]->op->temp == atoi(r->op->jids[0] + 1)) return true;
    for (int i = 0; str_eq(r->op->kind, "ContactCard") && i < a->ops.n; i++) { // what Undo makes again may not come before the deleting that waits
        if (behind_first(a->ops.v[i]->op) == FIRST_WAITS) return true;
        if (a->ops.v[i] == r) break;
    }
    if (r->op->type == OP_BRING || jmap_behind_bring(a, r)) return true; // see jmap_bring_run
    if ((r->held = !(leaving && now_s() >= a->leave_by) && letter_gap(a, r) > 0)) return true;
    if (r->op->type == OP_WITHDRAW) return false;
    if (lacking(a, r)) return true;
    if (jmap_withdrawn(a, r)) return true; // OP_UNSEND or OP_WITHDRAW is about to come
    if (r->op->type != OP_SEND) return false;
    if (r->submission) return r->again > time(NULL); // the server has it, and is asked again what became of it (902)
    if (r->again > time(NULL) || (jmap_settling(r) && r->look > time(NULL))) return true;
    i64 left = r->send_at - time(NULL);
    if (left <= 0) return false;
    // In parts it never waits on the server: each would wait there by itself, and whoever stops one lets the others go
    if (parts_many(r->op->json) && (left > SHORT_HOLD || str_eq(r->op->name, "later"))) return true;
    if (left > SHORT_HOLD) return left > a->ses->max_delay;
    return !leaving;
}
static bool through(const Rec *r) { return r->said || r->packed || r->submission || (r->outcome && !r->outcome[r->part]); } // all its parts have gone: it waits for our disk, or for a box, not for the server
PutOff jmap_ops_put_off(const Acc *a) {
    PutOff is = PUT_ON;
    for (int i = 0; i < a->ops.n; i++) if ((a->ops.v[i]->op->type == OP_SEND || a->ops.v[i]->op->type == OP_DRAFT) && (a->ops.v[i]->again > time(NULL) || (a->ops.v[i]->send_at <= time(NULL) && lacking(a, a->ops.v[i]))) && !through(a->ops.v[i])) {
        if (!a->ops.v[i]->lost) return PUT_PAUSE;
        is = PUT_LOST;
    }
    return is;
}
Net jmap_ops_run(Acc *a, bool leaving) {
    Net n = jmap_whose(a);
    if (n != NET_OK) return n;
    a->once_more = false;
    arrivals(a);
    for (int i = 0; i < a->ops.n && n == NET_OK && !atomic_load(&a->stop);) {
        if (must_stop(a) && jmap_ops_incoming(a)) { i = 0; continue; } // what has come may have taken the last one out (551)
        for (int k = i + 1; k < a->ops.n; k++) // that first: whatever stands before it in the queue may take long, or fail
            if (a->ops.v[k]->op->type == OP_WITHDRAW && !waits(a, a->ops.v[k], leaving)) { Rec *w = a->ops.v[k]; vec_del(&a->ops, k); vec_push(&a->ops, w); memmove(a->ops.v + i + 1, a->ops.v + i, (size_t)(a->ops.n - 1 - i) * sizeof *a->ops.v); a->ops.v[i] = w; break; }
        Rec *r = a->ops.v[i];
        if (waits(a, r, leaving)) { i++; continue; }
        *a->err = 0; // what one before this met with is over: "Cancelled." of a draft that we have broken off ourselves was said of a line that broke later (971)
        switch (r->op->type) {
        case OP_KEYWORDS: case OP_BOXES: case OP_DESTROY: {
            const int had = a->ops.n;
            n = jmap_held_touch(a);
            if (n == NET_OK && a->ops.n != had) { i = 0; continue; } // one of them is over
            if (n == NET_OK) n = run_emails(a, i);
            break;
        }
        case OP_BOX_NEW: n = run_box_new(a, r); break;
        case OP_BOX_SET: case OP_BOX_DEL: n = run_box(a, r); break;
        case OP_DRAFT: n = jmap_run_draft(a, r); break;
        case OP_SEND: n = jmap_run_send(a, r); break;
        case OP_FILED: n = jmap_run_filed(a, r); break;
        case OP_WITHDRAW: n = jmap_run_withdraw(a, r); break;
        case OP_UNSEND: n = jmap_run_unsend(a, r); break;
        case OP_PUT: n = run_put(a, r); break;
        case OP_DEL: n = run_del(a, r); break;
        case OP_SIEVE: n = run_sieve(a, r); break;
        case OP_VACATION: n = run_vacation(a, r); break;
        case OP_ANSWER: n = run_answer(a, r); break;
        case OP_BRING: break;
        }
        jmap_db_commit(a->store, false);
    }
    const int had = a->ops.n;
    if (n == NET_OK && !leaving) n = jmap_bring_run(a);
    for (int i = 0; a->ops.n < had && i < a->ops.n && !a->once_more; i++) a->once_more = a->ops.v[i]->op->type != OP_BRING && !waits(a, a->ops.v[i], leaving); // it has waited for a letter that is here now
    // Once for all of them: else a power cut brings the orders back, and carried out once more they put things back to what they were before the person's last change.
    // By the files, not under the lock of the log: the interface may want that
    if (a->carried && mail_to_disk()) a->carried = false;
    jmap_submitting(a, false); // whatever has come between two parts of a letter
    if (n == NET_OK && a->reread.n && (n = jmap_sync_fetch_known(a, (const char *const *)a->reread.v, a->reread.n)) == NET_OK) jmap_strs_free(&a->reread);
    return n;
}
// Whoever closes the program right after two changes of a meeting waits for the second letter, too: else it overtakes the first (1094). For so long, and then the rest goes at once
void jmap_ops_last(Acc *a) {
    a->leave_by = now_s() + 6; // engine_stop stands there for eight
    while (jmap_ops_run(a, true) == NET_OK && !atomic_load(&a->stop)) {
        double left = INFINITY;
        for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i]->held) left = MIN(left, letter_gap(a, a->ops.v[i]));
        if (left == INFINITY) return;
        jmap_submitting(a, true); // engine_stop waits for this as well
        for (const double until = MIN(now_s() + left, a->leave_by); now_s() < until && !atomic_load(&a->stop);) nanosleep(&(struct timespec){.tv_nsec = 50 * 1000000}, NULL);
    }
}
double jmap_ops_next(Acc *a) {
    double next = a->once_more ? now_s() : jmap_bring_next(a);
    for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i]->op->type == OP_BOX_DEL) next = MIN(next, now_s() + 2); // letters may be leaving it still, on the queue of another account
    for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i]->held) next = MIN(next, now_s() + letter_gap(a, a->ops.v[i])); // also where its time has come since
    for (int i = 0; i < a->ops.n; i++)
        if (lacking(a, a->ops.v[i])) continue;
        else if (behind_first(a->ops.v[i]->op) == FIRST_WAITS) next = MIN(next, now_s() + 10); // on the queue of another account
        else if (a->ops.v[i]->op->type == OP_SEND || a->ops.v[i]->op->type == OP_WITHDRAW || ((a->ops.v[i]->op->type == OP_PUT || a->ops.v[i]->op->type == OP_DRAFT || a->ops.v[i]->op->type == OP_FILED || a->ops.v[i]->op->type == OP_UNSEND) && a->ops.v[i]->again)) next = MIN(next, now_s() + (double)MAX(MAX(MAX(a->ops.v[i]->send_at, a->ops.v[i]->again) - time(NULL), jmap_settling(a->ops.v[i]) ? a->ops.v[i]->look - time(NULL) : 0), 0));
    for (int i = 0; i < a->held.n; i++) next = MIN(next, a->held.v[i].check);
    return next;
}
