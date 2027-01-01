// What must not wait for the sync: bodies, files up and down, and the push
// channel. A small pool of threads for every account, one more for the web.
#include "draw/image_box.h"
#include "mail/jmap_ops.h"
#include "sys/sys.h"
#include "crypto/crypto.h"
#include "draw/image.h"
#include <math.h>
static void blob_key(const Acc *a, const char *blob, char out[300]);
static bool kept_to_see(const Acc *a, const char *store, const char *blob, Buf *out);

typedef enum { JOB_BODY, JOB_BLOB, JOB_SOURCE, JOB_BRING, JOB_PHOTO, JOB_UPLOAD, JOB_IMPORT, JOB_BUSY, JOB_SHARE, JOB_REMOTE, JOB_POST, JOB_PROBE, JOB_TRIM, JOB_AHEAD, JOB_LIST } JobType;
struct Job {
    JobType type;
    char *id, *name, *mime;    // id: email, blob, contact or address
    char *user_, *secret, *server;
    Principal *who;            // to whom something is given. Nowhere else does it stand who that is
    char *mark, *copy;         // of a file of a letter that is being written: OutFile.mark, and the sealed copy that it has if its draft was taken away
    Strs hosts;                // accepted, for a probe
    bool token, looked;        // looked: it is not in the cache
    bool shown;                // it is for the person to see: what came over a connection behind which nobody has looked is good enough ("seen")
    double not_before; int strange; // strange: so often in a row the connection was gone behind the look
    char whose[17];            // the mark of the store that its ids belong to, as in Rec
    ImportAs as; int tries; bool sent; // of an import. id: its Message-ID; sent: it was asked for, and the answer was lost
    Buf data;
    i64 from, to;
    union { BlobFn blob; BusyFn busy; ShareFn share; void (*upload)(const char *, const char *, float, void *); void (*done)(bool, const char *, void *); ImportFn import; ListFn list; } fn;
    void *user;
    u64 gen, uid;              // uid: of an order of the account `gen`
    double told;
    HttpClient *http; Line *line; // of the thread that does it
};
static void job_free(Job *j) {
    if (j->secret) wipe(j->secret, strlen(j->secret));
    free(j->id); free(j->name); free(j->mime); free(j->user_); free(j->secret); free(j->server); free(j->mark); free(j->copy);
    buf_free(&j->data);
    jmap_strs_free(&j->hosts);
    principal_drop(j->who);
    free(j);
}

// ── Answers ─────────────────────────────────────────────────────
static const char *keep(Post *p, const char *s) { return s ? arena_strndup(&p->arena, s, strlen(s)) : NULL; }
static void answer_blob(const Job *j, Buf *data, const char *err) { // takes data
    Post *p = jmap_post_new(NULL, jmap_run_blob);
    p->fn.blob = j->fn.blob;
    p->user = j->user;
    p->a = keep(p, err);
    if (data) { p->buf = *data; *data = (Buf){0}; }
    jmap_post_send(p);
}
static void run_upload(Acc *a, Post *p) { (void)a; p->fn.upload(p->a, p->b, (float)p->x, p->user); }
static void answer_upload(const Job *j, const char *blob, const char *err, double progress) {
    Post *p = jmap_post_new(NULL, run_upload);
    p->fn.upload = j->fn.upload;
    p->user = j->user;
    p->a = keep(p, blob);
    p->b = keep(p, err);
    p->x = progress;
    jmap_post_send(p);
}
static void run_import(Acc *a, Post *p) { (void)a; p->fn.import(p->a, p->b, p->user); }
static void answer_import(const Job *j, const char *jid, const char *err) {
    Post *p = jmap_post_new(NULL, run_import);
    p->fn.import = j->fn.import;
    p->user = j->user;
    p->a = keep(p, jid);
    p->b = keep(p, err);
    jmap_post_send(p);
}
static void run_done(Acc *a, Post *p) { (void)a; p->fn.done(p->flag, p->a, p->user); }
static void answer_done(const Job *j, bool ok, const char *err) {
    Post *p = jmap_post_new(NULL, run_done);
    p->fn.done = j->fn.done;
    p->user = j->user;
    p->flag = ok;
    p->a = keep(p, err);
    jmap_post_send(p);
}
// ── Pictures that stand in a letter ─────────────────────────────
// They come with it, so its place for them is right from the first frame (459): those of letters whose text is fetched ahead are
// fetched as well, and how they begin goes to the reader together with the text. What is in them is looked at only in a box.
enum { AHEAD_EACH = 1 << 20, AHEAD_LETTER = 3 << 20, AHEAD_RUN = 64 << 20, BEGIN_EACH = 256 << 10, BEGIN_LETTER = 1 << 20, BEGIN_MOST = 16 };
static const char *picture_in(const Json *f, i64 *size) { // the blob; NULL: something else, or a large one
    const char *type = json_str(f, "type"), *cid = json_str(f, "cid"), *blob = json_str(f, "blobId");
    *size = json_int(f, "size", 0);
    return type && str_istarts(type, "image/") && cid && *cid && blob && *size > 0 && *size <= AHEAD_EACH ? blob : NULL;
}
static void begins_pack(const Acc *a, const Json *letter, Buf *out) { // only what lies on the disk
    const Json *files = json_get(letter, "attachments");
    i64 all = 0, size;
    int n = 0;
    for (const Json *f = files ? files->child : NULL; f && n < BEGIN_MOST; f = f->next) {
        const char *blob = picture_in(f, &size);
        Buf b = {0};
        if (!blob || (all += size) > BEGIN_LETTER) continue; // the text waits for it: a few milliseconds at most
        if (kept_to_see(a, NULL, blob, &b) && b.n) {
            u32 h[2] = {(u32)strlen(blob), (u32)MIN(b.n, (size_t)BEGIN_EACH)};
            buf_add(out, h, sizeof h), buf_add(out, blob, h[0]), buf_add(out, b.p, h[1]);
            n++;
        }
        buf_free(&b);
    }
}
static void job_add(Acc *a, Job *j);
static Job *job_new(JobType t, const char *id, const char *name, const char *mime);
static void pictures_ahead(Acc *a, const Json *letter) {
    static atomic_llong run; // of all accounts together, so that a new one does not bring hundreds of megabytes
    const Json *files = json_get(letter, "attachments");
    i64 all = 0, size;
    for (const Json *f = files ? files->child : NULL; f; f = f->next) {
        const char *blob = picture_in(f, &size);
        char key[300];
        if (!blob || (all += size) > AHEAD_LETTER) continue;
        blob_key(a, blob, key);
        if (jmap_cache_has(key)) continue;
        if (atomic_fetch_add(&run, size) + size > AHEAD_RUN) return;
        job_add(a, job_new(JOB_AHEAD, blob, NULL, NULL));
    }
}
static void answer_body(const Acc *a, const char *jid, const char *json, size_t n) { // json NULL: failed
    Post *p = jmap_post_new(a, jmap_run_body);
    p->ids = arena_alloc(&p->arena, sizeof *p->ids);
    p->ids[0] = arena_strndup(&p->arena, jid, strlen(jid));
    p->json = json ? json_parse(&p->arena, json, n) : NULL;
    if (p->json) begins_pack(a, p->json, &p->buf);
    jmap_post_send(p);
}
bool jmap_busy_list(const Json *list, Busy **out, int *n) {
    Vec(Busy) all = {0};
    bool whole = true;
    for (const Json *b = list ? list->child : NULL; b; b = b->next) {
        const char *from = json_str(b, "utcStart"), *to = json_str(b, "utcEnd"), *st = json_str(b, "busyStatus");
        const Busy x = {from ? time_parse_iso(from) : 0, to ? time_parse_iso(to) : 0, str_eq(st, "tentative") ? 1 : str_eq(st, "unavailable") ? 2 : 0};
        if (!x.from || !x.to || x.to < x.from) whole = false;
        else if (x.to > x.from) vec_push(&all, x);
    }
    *out = all.v, *n = all.n;
    return whole;
}
static void run_busy(Acc *a, Post *p) {
    if (!p->flag) { jmap_busy_here(a ? a->id : 0, p->a, (i64)p->x, (i64)p->uid, p->fn.busy, p->user); return; }
    Busy *all;
    int n;
    const bool known = jmap_busy_list(p->json, &all, &n);
    p->fn.busy(p->a, all, known ? n : 0, known, p->user);
    free(all);
}
static void answer_busy(const Acc *a, const Job *j, const Json *list) { // list NULL: the server does not say; perhaps a calendar that is here does
    Post *p = jmap_post_new(a, run_busy);
    p->fn.busy = j->fn.busy;
    p->user = j->user;
    p->a = keep(p, j->id);
    p->x = (double)j->from;
    p->uid = (u64)j->to;
    p->flag = list;
    if (list) {
        Buf b = {0};
        json_write(list, &b);
        p->json = json_parse(&p->arena, b.p, b.n);
        buf_free(&b);
    }
    jmap_post_send(p);
}
enum { SHARES_NONE, SHARES_LIST, SHARES_FOUND };
static void run_share(Acc *a, Post *p) {
    if (p->n == SHARES_NONE) { p->fn.share(p->flag ? &(Shares){.most = SHARE_READ, .unsure = true} : NULL, p->a, p->user); return; }
    const bool list = p->n == SHARES_LIST;
    if (a && list && jmap_share_newest(a, (int)p->uid) && !a->parent) { // the sign beside it, before the next look at everything brings it. Not where that has said something since
        const bool any = p->shares.n;
        Mailbox *b = p->kind == SHARE_BOX ? box_get(model_box_id(a->id, p->b)) : NULL;
        if (b) b->shared = any;
        for (int i = 0; i < cal_count() && p->kind == SHARE_CALENDAR; i++) if (cal_at(i)->account == a->id && str_eq(cal_at(i)->jid, p->b)) cal_at(i)->shared = any;
        for (int i = 0; i < book_count() && p->kind == SHARE_BOOK; i++) if (book_at(i)->account == a->id && str_eq(book_at(i)->jid, p->b)) book_at(i)->shared = any;
        model_changed(p->kind == SHARE_BOX ? CH_BOXES : p->kind == SHARE_BOOK ? CH_CONTACTS : CH_CALENDAR);
    }
    p->fn.share(&(Shares){.v = p->shares.v, .n = p->shares.n, .most = list ? MAX(p->num, SHARE_READ) : SHARE_READ, .renames = p->flag, .stuck = p->x > 0, .found = !list}, p->a, p->user);
}
static void answer_share(Post *p, const Job *j, int what, int most, int asked, const char *err) { // who it is about stands in the post already
    p->kind = (int)j->to;
    p->n = what;
    p->num = most;
    p->uid = (u64)asked;
    p->b = keep(p, j->id);
    p->fn.share = j->fn.share;
    p->user = j->user;
    p->a = keep(p, err);
    jmap_post_send(p);
}
static void fail(const Acc *a, const Job *j, const char *why) {
    switch (j->type) {
    case JOB_BODY: answer_body(a, j->id, NULL, 0); break;
    case JOB_UPLOAD: answer_upload(j, NULL, why, 0); break;
    case JOB_IMPORT: answer_import(j, NULL, why); break;
    case JOB_BRING: jmap_bring_say(j->gen, j->uid, BRING_LATER, why); break;
    case JOB_POST: answer_done(j, false, why); break;
    case JOB_PHOTO: case JOB_PROBE: case JOB_TRIM: case JOB_AHEAD: break;
    case JOB_BUSY: answer_busy(a, j, NULL); break;
    case JOB_SHARE: answer_share(jmap_post_new(a, run_share), j, SHARES_NONE, 0, 0, tr("There is no connection to the server right now.")); break; // not `why`: it promises that what one does is kept and sent later
    default: answer_blob(j, NULL, why);
    }
}

// ── Bodies ──────────────────────────────────────────────────────
// With the mark of the store that the name is of: another server gives the same one to something else. store NULL: that of now. What an earlier version kept without a mark is not found any more
static void kept_key(const Acc *a, const char *kind, const char *store, const char *name, char out[300]) {
    char now[17];
    if (!store) jmap_store_now(a, now), store = now;
    u8 h[32]; // an id has up to 255 characters (RFC 8620, 1.2), and none is cut: two that begin alike would be one. Of a long one it is the hash
    char hash[41];
    sha256(name, strlen(name), h);
    for (int i = 0; i < 20; i++) snprintf(hash + 2 * i, 3, "%02x", h[i]);
    const bool fits = strlen(name) < 140;
    snprintf(out, 300, fits ? "%d/%.100s/%.16s/%s/%s" : "%d/%.100s/%.16s/%s/#%s", a->id, a->email, *store ? store : "?", kind, fits ? name : hash);
}
void jmap_body_key(const Acc *a, const char *jid, char out[300]) { kept_key(a, "body", NULL, jid, out); }
void jmap_blob_key(const Acc *a, const char *store, const char *blob, char out[300]) { kept_key(a, "blob", store, blob, out); }
static void blob_key(const Acc *a, const char *blob, char out[300]) { jmap_blob_key(a, NULL, blob, out); }
static bool kept_to_see(const Acc *a, const char *store, const char *blob, Buf *out) { // for whoever only looks at it: also what came while nobody knew who was there (came_key)
    char key[300];
    jmap_blob_key(a, store, blob, key);
    const bool is = jmap_cache_get(key, out);
    if (is && out->n) return true;
    buf_free(out);
    kept_key(a, "seen", store, blob, key);
    return jmap_cache_get(key, out) || is;
}

static bool bodies_ask(Acc *a, HttpClient *h, Session *s, const char *const *ids, int n, bool tell, int most) { // most: bytes of one part; 0: all of them, for the few letters that are longer
    Req q;
    jmap_req_start(&q, s);
    int c = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jw_key(&q.w, "ids");
    jw_arr(&q.w);
    for (int i = 0; i < n; i++) jw_str(&q.w, ids[i]);
    jw_end_arr(&q.w);
    jw_key(&q.w, "properties"); jw_raw(&q.w, JMAP_EMAIL_BODY);
    jw_key(&q.w, "bodyProperties"); jw_raw(&q.w, JMAP_BODY_PART);
    jw_kbool(&q.w, "fetchHTMLBodyValues", true);
    jw_kbool(&q.w, "fetchTextBodyValues", true);
    if (most) jw_kint(&q.w, "maxBodyValueBytes", most);
    jmap_req_close(&q);
    char store[17]; // before it is asked: the address may lead to another server when the answer is here
    jmap_store_now(a, store);
    bool ok = jmap_req_send(&q, a, h, s->auth) == NET_OK;
    const Json *list = ok ? json_get(jmap_req_result(&q, c, "Email/get"), "list") : NULL;
    bool *got = xcalloc((size_t)n, sizeof *got);
    for (const Json *e = list ? list->child : NULL; e; e = e->next) {
        const char *id = json_str(e, "id");
        char key[300];
        Buf b = {0};
        if (!id) continue;
        for (int i = 0; i < n; i++) got[i] |= str_eq(ids[i], id);
        const bool cut = jmap_body_cut(e);
        if (cut && most && bodies_ask(a, h, s, &id, 1, tell, 0)) continue; // else what there is, and the reader says so
        json_write(e, &b);
        kept_key(a, "body", store, id, key);
        if (!cut) jmap_cache_put(key, b.p, b.n); // the next time it is asked for again
        if (tell) answer_body(a, id, b.p, b.n); else pictures_ahead(a, e);
        buf_free(&b);
    }
    bool all = list != NULL;
    for (int i = 0; i < n; i++) {
        all &= got[i];
        if (got[i] || !tell || !most) continue; // the whole was asked for in vain: who asked has the beginning
        char key[300];
        Buf b = {0};
        jmap_body_key(a, ids[i], key);
        if (!jmap_cache_get(key, &b)) buf_free(&b); // one that an earlier version kept although it was cut
        answer_body(a, ids[i], b.p, b.n);
        buf_free(&b);
    }
    free(got);
    jmap_req_free(&q);
    return most ? list != NULL : all;
}
bool jmap_bodies_fetch(Acc *a, HttpClient *h, const char *const *ids, int n, bool tell) {
    Session *s = jmap_acc_session(a);
    for (int i = 0; !s && tell && i < n; i++) answer_body(a, ids[i], NULL, 0); // the connection went a moment ago: else the letter would be opening for ever
    if (!s) return false;
    const bool ok = bodies_ask(a, h, s, ids, n, tell, 4 << 20);
    jmap_session_drop(s);
    return ok;
}

// ── Down and up ─────────────────────────────────────────────────
static bool still_wanted(size_t done, size_t total, void *user) { (void)done; (void)total; return !atomic_load(&((Acc *)user)->stop); }
static void expand(Buf *out, const char *template, const char *const *vars) { // RFC 6570, the simple form
    while (*template) {
        size_t n = strcspn(template, "{");
        buf_add(out, template, n);
        template += n;
        if (!*template) return;
        size_t k = strcspn(++template, "}");
        for (int i = 0; vars[i]; i += 2) if (strlen(vars[i]) == k && !strncmp(vars[i], template, k)) url_encode(out, vars[i + 1], "");
        template += k + (template[k] == '}');
    }
}
// The bytes bear the mark of the connection over which they came. Where nobody has looked who is there they are kept for showing alone, apart ("seen"): no letter goes out with them
static void came_key(Acc *a, const char *blob, u64 over, char out[300]) {
    char store[17] = "";
    pthread_mutex_lock(&a->mu);
    for (int i = 0; over && i < COUNT(a->proved); i++) if (a->proved[i].over == over) memcpy(store, a->proved[i].store, sizeof store);
    pthread_mutex_unlock(&a->mu);
    kept_key(a, *store ? "blob" : "seen", *store ? store : NULL, blob, out);
}
bool jmap_download_or(Acc *a, HttpClient *h, const char *blob, const char *name, const char *type, Buf *out, bool *gone, char err[ERR_TEXT]) {
    char key[300];
    blob_key(a, blob, key);
    if (jmap_cache_get(key, out)) return true;
    kept_key(a, "seen", NULL, blob, key);
    if (jmap_cache_get(key, out)) return true;
    Session *s = jmap_acc_session(a);
    if (!s || !s->download) { snprintf(err, ERR_TEXT, "%s", tr("This needs a connection to the server, and there is none right now.")); jmap_session_drop(s); return false; }
    Buf url = {0};
    expand(&url, s->download, (const char *const[]){"accountId", s->account[CAP_MAIL], "blobId", blob, "name", name && *name ? name : "file", "type",
           type && *type ? type : "application/octet-stream", NULL});
    HttpRes r;
    bool ok = http_do(h, &(HttpReq){.method = "GET", .url = url.p, .headers = (const char *const[]){s->auth, NULL}, .timeout = 60, .max_size = (size_t)256 << 20,
                                    .progress = still_wanted, .user = a}, &r);
    Net n = jmap_http_result(&r, ok, NULL, err);
    *gone = ok && r.status == 404;
    if (*gone) snprintf(err, ERR_TEXT, "%s", tr("This file is no longer on the server."));
    if (n == NET_OK) {
        came_key(a, blob, r.over, key);
        jmap_cache_put(key, r.body.p, r.body.n);
        buf_free(out);
        *out = r.body;
        r.body = (Buf){0};
    }
    http_res_free(&r);
    buf_free(&url);
    jmap_session_drop(s);
    return n == NET_OK;
}
bool jmap_download(Acc *a, HttpClient *h, const char *blob, const char *name, const char *type, Buf *out, char err[ERR_TEXT]) {
    bool gone = false;
    return jmap_download_or(a, h, blob, name, type, out, &gone, err);
}
_Thread_local bool jmap_over_quota;
Net jmap_upload_bytes(Acc *a, Line *l, const void *p, size_t n, const char *type, bool (*progress)(size_t, size_t, void *), void *user, char **blob, char err[ERR_TEXT]) {
    Session *s = jmap_acc_session(a);
    *blob = NULL;
    jmap_over_quota = false;
    if (!s || !s->upload) { jmap_session_drop(s); snprintf(err, ERR_TEXT, "%s", tr("There is no connection to the server right now.")); return NET_OFFLINE; }
    if ((i64)n > s->max_upload) {
        snprintf(err, ERR_TEXT, tr("This file is too large: the server takes at most %lld MB."), (long long)(s->max_upload / 1000000));
        jmap_session_drop(s);
        return NET_REFUSED;
    }
    u64 over;
    if (!jmap_line_file(a, l, &over, err)) { jmap_session_drop(s); return NET_OFFLINE; } // not one byte before it is known who gets it
    pthread_mutex_lock(&a->mu);
    while (a->uploads >= s->max_uploads && !atomic_load(&a->stop)) pthread_cond_wait(&a->slot, &a->mu);
    a->uploads++;
    pthread_mutex_unlock(&a->mu);
    Buf url = {0}, ct = {0};
    const char *own = NULL;
    for (int i = 0; a->parent && i < s->all.n; i++) if (s->all.v[i].ours && s->all.v[i].caps & 1u << CAP_MAIL) { own = s->all.v[i].jid; break; }
    expand(&url, s->upload, (const char *const[]){"accountId", own && atomic_load(&a->upload_own) ? own : s->account[CAP_MAIL], NULL});
    buf_str(&ct, "Content-Type: ");
    bool plain = type && *type;
    for (const char *c = type; c && *c; c++) plain &= *c > 31 && *c < 127;
    buf_str(&ct, plain ? type : "application/octet-stream");
    HttpRes r;
    bool ok = http_do(l->http, &(HttpReq){.method = "POST", .url = url.p, .over = over, .headers = (const char *const[]){s->auth, ct.p, NULL}, .body = p ? p : "", .body_n = n, .timeout = 60,
                                    .progress = progress ? progress : still_wanted, .user = progress ? user : a}, &r);
    pthread_mutex_lock(&a->mu);
    a->uploads--;
    pthread_cond_broadcast(&a->slot);
    pthread_mutex_unlock(&a->mu);
    Net res = jmap_http_result(&r, ok, NULL, err);
    if (r.stranger) jmap_line_file(a, l, &over, err); // gone in the last moment: it is looked, and then it goes
    log_msg("jmap: %zu bytes up%s, status %d", n, progress ? "" : ", for nobody in particular", r.status);
    if (res == NET_OK) {
        Arena arena = {0};
        const Json *said = json_parse(&arena, r.body.p, r.body.n);
        const char *id = json_int(said, "size", (i64)n) == (i64)n ? json_str(said, "blobId") : NULL; // it has only a part of it, or another one
        if (id) *blob = xstrdup(id);
        else { res = NET_LATER; snprintf(err, ERR_TEXT, "%s", tr("The server did not say where it put the file. Try again.")); }
        arena_free(&arena);
    } else if (r.status == 403 && own && !atomic_load(&a->upload_own)) {
        atomic_store(&a->upload_own, true);
        http_res_free(&r); buf_free(&url); buf_free(&ct);
        jmap_session_drop(s);
        return jmap_upload_bytes(a, l, p, n, type, progress, user, blob, err);
    } else if (r.status == 413) snprintf(err, ERR_TEXT, "%s", tr("This file is too large for the server."));
    else if (r.status == 403) { // it is this file that is not wanted, the name and the password are right
        Arena arena = {0};
        const char *why = json_str(json_parse(&arena, r.body.p, r.body.n), "detail");
        jmap_over_quota = str_ifind(why, "quota") != NULL;
        if (why) snprintf(err, ERR_TEXT, tr("The server refused this: %.200s"), CLIP(why, 200)); else snprintf(err, ERR_TEXT, "%s", tr("The server refused this. The log has the details."));
        res = NET_REFUSED;
        arena_free(&arena);
    }
    http_res_free(&r);
    buf_free(&url);
    buf_free(&ct);
    jmap_session_drop(s);
    return res;
}
static int up_at(const Acc *a, const u8 sum[32], size_t n) { for (int i = 0; i < a->ups.n; i++) if (a->ups.v[i].n == n && !memcmp(a->ups.v[i].sum, sum, 32)) return i; return -1; }
static void up_drop(Acc *a, int i) { free(a->ups.v[i].blob); vec_del(&a->ups, i); }
Net jmap_upload_file(Acc *a, Line *l, const void *p, size_t n, const char *type, bool (*progress)(size_t, size_t, void *), void *user, char **blob, char err[ERR_TEXT]) {
    enum { SMALL = 1 << 16, MOST = 8, FRESH = 600 }; // seconds: servers keep what nothing holds for an hour or so
    if (n < SMALL) return jmap_upload_bytes(a, l, p, n, type, progress, user, blob, err);
    u8 sum[32];
    sha256(p, n, sum);
    *blob = NULL;
    pthread_mutex_lock(&a->mu);
    for (int i; (i = up_at(a, sum, n)) >= 0;) {
        if (!a->ups.v[i].going) {
            if (now_s() - a->ups.v[i].at > FRESH) { up_drop(a, i); break; }
            *blob = xstrdup(a->ups.v[i].blob);
            pthread_mutex_unlock(&a->mu);
            jmap_over_quota = false;
            log_msg("jmap: %zu bytes are there already", n);
            return NET_OK;
        }
        struct timespec until;
        clock_gettime(CLOCK_MONOTONIC, &until);
        until.tv_nsec += 250000000;
        if (until.tv_nsec >= 1000000000) until.tv_nsec -= 1000000000, until.tv_sec++;
        pthread_cond_timedwait(&a->slot, &a->mu, &until);
        pthread_mutex_unlock(&a->mu);
        if (atomic_load(&a->stop) || (progress && !progress(0, n, user))) { snprintf(err, ERR_TEXT, "%s", tr("Cancelled.")); return NET_OFFLINE; }
        pthread_mutex_lock(&a->mu);
    }
    Up up = {.n = n, .going = true};
    memcpy(up.sum, sum, 32);
    vec_push(&a->ups, up);
    pthread_mutex_unlock(&a->mu);
    Net r = jmap_upload_bytes(a, l, p, n, type, progress, user, blob, err);
    pthread_mutex_lock(&a->mu);
    int i = up_at(a, sum, n);
    if (i >= 0 && (r != NET_OK || !*blob)) up_drop(a, i);
    else if (i >= 0) a->ups.v[i].blob = xstrdup(*blob), a->ups.v[i].going = false, a->ups.v[i].at = now_s();
    for (int k = 0; a->ups.n > MOST && k < a->ups.n;) if (!a->ups.v[k].going) up_drop(a, k); else k++; // the oldest first
    pthread_cond_broadcast(&a->slot);
    pthread_mutex_unlock(&a->mu);
    return r;
}
void jmap_uploads_forget(Acc *a) {
    pthread_mutex_lock(&a->mu);
    for (int i = a->ups.n; i-- > 0;) if (!a->ups.v[i].going) up_drop(a, i);
    pthread_mutex_unlock(&a->mu);
}
typedef struct { Acc *a; Job *j; } Upload;
static bool upload_progress(size_t done, size_t total, void *user) {
    Upload *u = user;
    if (done && now_s() - u->j->told > 0.1 && total) { u->j->told = now_s(); answer_upload(u->j, NULL, NULL, 0.98 * (double)done / (double)total); }
    bool wanted = !atomic_load(&u->a->stop);
    pthread_mutex_lock(&u->a->mu);
    for (int i = 0; i < u->a->unwanted.n; i++) wanted &= u->a->unwanted.v[i] != u->j->user;
    pthread_mutex_unlock(&u->a->mu);
    return wanted;
}
static void source(Acc *a, Job *j) {
    char err[ERR_TEXT] = "";
    snprintf(err, sizeof err, "%s", tr("This letter is no longer on the server."));
    Session *s = jmap_acc_session(a);
    Buf out = {0};
    char *blob = NULL;
    if (s) {
        Req q;
        jmap_req_start(&q, s);
        int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){j->id}, 1, "[\"blobId\"]");
        if (jmap_req_send(&q, a, j->http, s->auth) == NET_OK) {
            const char *b = json_str(json_path(jmap_req_result(&q, c, "Email/get"), "list/0"), "blobId");
            if (b) blob = xstrdup(b);
        } else memcpy(err, q.err, sizeof err);
        jmap_req_free(&q);
    }
    bool ok = blob && jmap_download(a, j->http, blob, "message.eml", "message/rfc822", &out, err);
    answer_blob(j, ok ? &out : NULL, ok ? NULL : err);
    free(blob);
    buf_free(&out);
    jmap_session_drop(s);
}
// When its Date header says, so that it lies where it belongs and not on top; else when the mbox says it came. 0: nobody knows
static i64 import_date(const Job *j) {
    const char *p = j->data.p, *end = p + j->data.n, *d = NULL;
    for (const char *s = p, *nl; s < end && *s != '\n' && *s != '\r'; s = nl + 1) { // not behind the header: a letter may talk of another one
        if (end - s > 5 && !strncasecmp(s, "Date:", 5)) { d = s + 5; break; }
        if (!(nl = memchr(s, '\n', (size_t)(end - s)))) break;
    }
    i64 when = 0;
    if (d && !(j->as.sure && j->as.date > 0)) {
        char v[100];
        snprintf(v, sizeof v, "%.*s", (int)MIN(end - d, 99), d);
        for (char *c = v; *c; c++) if (*c == '\r' || *c == '\n') *c = ' '; // it may go on in the next line
        d = v + strspn(v, " \t");
        struct tm tm = {0};
        const char *comma = memchr(d, ',', strnlen(d, 5));
        const char *rest = strptime(comma ? comma + 1 : d, " %d %b %Y %H:%M", &tm);
        int zone = 0;
        if (rest && *rest == ':') rest += strspn(rest, ":0123456789");
        if (rest && sscanf(rest, " %5d", &zone) != 1) zone = 0;
        if (rest && tm.tm_year > 70) when = timegm(&tm) - (zone / 100 * 3600 + zone % 100 * 60);
    }
    const i64 latest = time(NULL) + 86400;
    if (when <= 0 || when >= latest) when = j->as.date;
    return when > 0 && when < latest ? when : 0;
}
static void run_import_goes(Acc *a, Post *p) { // what was said of one that waited is over
    (void)p;
    Account *m = a ? account_get(a->id) : NULL;
    if (!m || !m->error || !(str_eq(m->error, jmap_bar_text(BAR_FILES)) || str_eq(m->error, jmap_bar_text(BAR_STATE)) || str_eq(m->error, jmap_bar_text(BAR_BUSY)))) return;
    account_unsay(m, m->error);
    free(m->error);
    m->error = NULL;
    model_changed(CH_ACCOUNTS);
}
static void run_import_slow(Acc *a, Post *p) { // p->a: why; NULL: the server takes only so many in an hour
    account_say(a ? account_get(a->id) : NULL, p->a ? p->a : tr("The server takes only so many letters in an hour. The import goes on by itself while Fosta runs."));
}
// Does this very letter lie in the mailbox already? *id: the one there, NULL: no. By its Message-ID and its size; without one, or where the server has added line ends, by its words
static Net import_there(Acc *a, Job *j, const Session *s, const char *box, char **id, char err[ERR_TEXT]) {
    i64 longer = LINE_ENDS, lines = 0; // a server may write each line end with one byte more
    for (size_t i = 0; i < j->data.n; i++) lines += j->data.p[i] == '\n' && (!i || j->data.p[i - 1] != '\r');
    longer = MAX(longer, lines + 2);
    Net n = NET_OK;
    bool more_there = true;
    for (i64 from = 0, page = 0; more_there && page < 200 && !*id && n == NET_OK; page++) {
        Req q;
        jmap_req_start(&q, s);
        int c = jmap_req_open(&q, CAP_MAIL, "Email/query"), g;
        jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "inMailbox", box); jw_kint(&q.w, "minSize", (i64)j->data.n); jw_kint(&q.w, "maxSize", (i64)j->data.n + longer + 1); jw_end_obj(&q.w);
        if (from) jw_kint(&q.w, "position", from);
        jw_kint(&q.w, "limit", MIN(50, s->max_get));
        jmap_req_close(&q);
        g = jmap_req_open(&q, CAP_MAIL, "Email/get");
        jmap_req_ref(&q, "#ids", c, "Email/query", "/ids");
        jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"messageId\",\"size\",\"blobId\"]");
        jmap_req_close(&q);
        n = jmap_req_send(&q, a, j->http, s->auth);
        if (n != NET_OK) memcpy(err, q.err, ERR_TEXT);
        const Json *list = json_get(jmap_req_result(&q, g, "Email/get"), "list"), *found = jmap_req_result(&q, c, "Email/query");
        more_there = jmap_page_full(found, MIN(50, s->max_get)), from += more_there ? json_get(found, "ids")->len : 0;
        for (const Json *e = list && list->type == J_ARR ? list->child : NULL; e && !*id && n == NET_OK; e = e->next) {
            const Json *mid = json_at(json_get(e, "messageId"), 0);
            const char *name = mid && mid->type == J_STR ? mid->str : NULL, *jid = json_str(e, "id"), *blob = json_str(e, "blobId");
            const i64 more = json_int(e, "size", 0) - (i64)j->data.n;
            if (!jid || more < 0 || more > longer || !str_eq(name, j->id)) continue;
            Buf file = {0};
            if (j->id && !more) *id = xstrdup(jid);
            else if (blob && jmap_download(a, j->http, blob, "message.eml", "message/rfc822", &file, err)) { if (jmap_same_words(&file, &j->data)) *id = xstrdup(jid); }
            else if (blob) n = NET_LATER; // not knowing is not "it is another one"
            buf_free(&file);
        }
        jmap_req_free(&q);
    }
    return n;
}
// What it is, for an order that is given before the letter has been fetched: taken back while it goes up, it would be one that nobody knows, and it would stay (letter_look). Its name is
// as we read it here. A server may read an odd one in another way, so this never proves another mailbox: "own"
static void import_known(Acc *a, const Job *j, const char *id, i64 size, i64 date) {
    if ((!j->id || !*j->id) && (!size || !date)) return;
    JW w = {0};
    jw_obj(&w); jw_kstr(&w, "id", id); jw_kbool(&w, "own", true);
    if (j->id && *j->id) jw_kstr(&w, "mid", j->id);
    if (size && date) jw_kint(&w, "size", size), jw_kint(&w, "date", date);
    jw_end_obj(&w);
    pthread_mutex_lock(&a->mu);
    jmap_map_put(&a->came_in, id, w.b.p);
    pthread_mutex_unlock(&a->mu);
    buf_free(&w.b);
}
extern atomic_int jmap_pause; // jmap_send.c
static bool import(Acc *a, Job *j) { // false: not yet. It waits, and is tried again (733)
    enum { TRIES = 20 }; // of one letter that the server says it cannot take just now: some ten minutes at least. Without a connection it waits for ever
    char err[ERR_TEXT] = "", *blob = NULL, *made = NULL, *there = NULL, *box = jmap_ref_find(a, j->name && *j->name ? j->name : "#inbox");
    double wait = 0;
    i64 size = 0;
    bool quota = false;
    Session *s = jmap_acc_session(a);
    Net n = !s ? NET_OFFLINE : !box ? NET_LATER : NET_OK;
    if (n != NET_OK) snprintf(err, sizeof err, "%s", s ? tr("This mailbox does not exist on the server yet. Try again in a moment.") : tr("There is no connection to the server right now."));
    if (n == NET_OK && (j->as.look || j->sent)) n = import_there(a, j, s, box, &there, err);
    if (n == NET_OK && there) made = xstrdup(j->sent ? there : ""); // it did arrive, and only the answer was lost; or it is not ours
    if (n == NET_OK && !made) n = jmap_upload_bytes(a, j->line, j->data.p, j->data.n, "message/rfc822", NULL, NULL, &blob, err);
    // Not this letter is refused: there were too many of late. Stalwart takes 1000 uploads and 50 MB in an hour, 0.15 says it with 403 and 1.x with 429. Another quota is that of the mailbox, and waiting does not help
    if (n != NET_OK && str_ifind(err, "upload quota")) quota = true, n = NET_LATER, wait = jmap_pause * 5;
    if (n == NET_OK && !made) {
        Order q;
        jmap_req_start(&q, s);
        int c = jmap_order_open(&q, CAP_MAIL, "Email/import");
        jw_key(&q.w, "emails"); jw_obj(&q.w); jw_key(&q.w, "m"); jw_obj(&q.w);
        jw_kstr(&q.w, "blobId", blob);
        jw_key(&q.w, "mailboxIds"); jw_obj(&q.w); jw_kbool(&q.w, box, true); jw_end_obj(&q.w);
        jw_key(&q.w, "keywords"); jw_obj(&q.w);
        static const struct { u32 flag; const char *word; } KEYS[] = {{F_SEEN, "$seen"}, {F_STAR, "$flagged"}, {F_ANSWERED, "$answered"}, {F_FORWARDED, "$forwarded"}};
        for (int i = 0; i < COUNT(KEYS); i++) if (j->as.flags & KEYS[i].flag) jw_kbool(&q.w, KEYS[i].word, true);
        jw_end_obj(&q.w);
        const i64 when = import_date(j);
        char iso[24];
        if (when) time_iso(iso, when), jw_kstr(&q.w, "receivedAt", iso);
        jw_end_obj(&q.w); jw_end_obj(&q.w);
        jmap_req_close(&q);
        n = jmap_order_send(&q, a, j->line, s->auth);
        wait = q.wait;
        if (n == NET_OK) {
            const Json *res = jmap_req_result(&q, c, "Email/import"), *bad = json_path(res, "notCreated/m");
            const char *id = json_str(json_path(res, "created/m"), "id"), *type = res ? json_str(bad, "type") : jmap_req_error(&q, c), *why = res ? json_str(bad, "description") : jmap_req_error_text(&q, c);
            j->sent = false;
            size = json_int(json_path(res, "created/m"), "size", 0);
            if (id || str_eq(type, "alreadyExists")) made = xstrdup(id ? id : "");
            else {
                if (a->parent && str_eq(type, "blobNotFound")) atomic_store(&a->upload_own, true);
                n = !type || jmap_is_passing(type) || str_eq(type, "blobNotFound") || (why && str_ifind(why, "try again")) ? NET_LATER : NET_REFUSED;
                snprintf(err, sizeof err, why ? tr("The server did not take this letter: %.180s") : tr("The server did not take this letter."), CLIP(why, 180));
            }
        } else j->sent |= !q.not_done, memcpy(err, q.err, sizeof err);
        jmap_req_free(&q);
    }
    if (n == NET_OFFLINE && j->line->strange && ++j->strange < 5) { free(blob); free(made); free(there); free(box); jmap_session_drop(s); return false; } // nothing has left: it is looked who is there, and it goes again at once
    j->strange = 0;
    const Bar bar = n == NET_OFFLINE ? j->line->bar : BAR_NONE; // it cannot go to this server: it waits, and that is said
    const bool over = made || n == NET_REFUSED || (n == NET_LATER && !quota && ++j->tries >= TRIES);
    if (made && *made) import_known(a, j, made, size, import_date(j)); // before anybody hears of it
    if (over) answer_import(j, made, made ? NULL : err);
    pthread_mutex_lock(&a->mu);
    if (quota && (!a->import_told || now_s() > a->import_told + 3600)) a->import_told = now_s(), jmap_post_send(jmap_post_new(a, run_import_slow));
    if (bar && (!a->import_told || now_s() > a->import_told + 3600)) {
        Post *p = jmap_post_new(a, run_import_slow);
        p->a = jmap_bar_text(bar);
        a->import_told = now_s(), jmap_post_send(p);
    }
    if (bar) wait = 60, a->import_barred = true;
    else if (made && a->import_barred) a->import_barred = false, a->import_told = 0, jmap_post_send(jmap_post_new(a, run_import_goes));
    if (made) a->import_fails = 0;
    else if (n != NET_REFUSED) { // the others would meet the same
        if (now_s() >= a->imports_at) a->import_fails++; // several of them may have met it at once
        a->imports_at = MAX(a->imports_at, now_s() + MAX(wait, MIN(1 << MIN(a->import_fails - 1, 5), 30)));
        log_msg("import: %s, again in %.0f s", err, a->imports_at - now_s());
    }
    if (!bar && (made || n == NET_OFFLINE || n == NET_AUTH)) { // the push may be slow, or absent; or the line is dead, and the worker has not met that yet
        a->sync_now = true;
        pthread_cond_signal(&a->wake);
    }
    pthread_mutex_unlock(&a->mu);
    jmap_session_drop(s);
    free(blob); free(made); free(there); free(box);
    j->looked = true;
    return over;
}
void jmap_photo_keep(const Acc *a, const char *blob, const Buf *file) {
    char key[300];
    blob_key(a, blob, key);
    jmap_cache_put(key, file->p, file->n);
}
// Where its bytes may lie: under the mark of our store, and, a line below, as they came over a connection at which nobody had looked yet who is there (came_key)
char *jmap_photo_name(const Acc *a, const char *blob) {
    char key[300], seen[300];
    Buf b = {0};
    blob_key(a, blob, key), kept_key(a, "seen", NULL, blob, seen);
    buf_fmt(&b, "%s\n%s", key, seen);
    return b.p;
}
bool jmap_photo_kept(const Acc *a, const char *blob, Buf *out) {
    return kept_to_see(a, NULL, blob, out) && out->n;
}
static Image *stamp_size(const Buf *file) { return image_foreign(file->p, file->n, &(ImageAsk){.most_w = 512, .most_h = 512}, NULL); } // a phone's picture would take 50 MB, and there may be thousands
Image *jmap_photo_read(const Acc *a, const char *src, const char *uri) {
    char key[300], type[48];
    Buf raw = {0};
    Image *im = data_url(uri, strlen(uri), type, &raw) ? stamp_size(&raw) : NULL;
    blob_key(a, src, key);
    if (im && !jmap_cache_has(key)) jmap_photo_keep(a, src, &raw); // for engine_photo: in the card it is only as long as nobody changes it
    buf_free(&raw);
    return im;
}
static void photo_show(Acc *a, const Job *j, const Buf *file) { // file NULL: the job has it with it
    Post *p = jmap_post_new(a, jmap_run_photo);
    p->a = keep(p, j->id);
    p->b = keep(p, j->name);
    p->images = arena_alloc(&p->arena, sizeof *p->images);
    p->images[0] = file ? stamp_size(file) : jmap_photo_read(a, j->name, j->data.p);
    jmap_post_send(p);
}
static void photo(Acc *a, Job *j) {
    Buf b = {0};
    char err[ERR_TEXT] = "";
    if (jmap_download(a, j->http, j->name, "photo", j->mime, &b, err)) photo_show(a, j, &b);
    buf_free(&b);
}

static bool looked_over(Acc *a, Line *l), looked_soon(Acc *a, Line *l);
static bool of_before(const Acc *a, const Job *j);
// ── Who somebody is on the server ───────────────────────────────
// Always a Principal (principal.c), made out of the one object that names them
typedef Vec(Principal *) People;
static void people_free(People *v) { for (int i = 0; i < v->n; i++) principal_drop(v->v[i]); vec_free(v); }
static const char *unread(void) { return tr("Fosta does not understand the server's answer, so nothing was changed."); }
static bool answers(const Json *list) { return list && list->type == J_ARR; }
static bool is_theirs(const Principal *p, const char *email) { return principal_address(p) && str_ieq(principal_address(p), email); }
// All whom an answer to Principal/get names. False: one of them does not fit together, or stands there twice, and then none of it counts
static bool people_read(const Json *list, People *out) {
    bool good = answers(list);
    for (const Json *x = good ? list->child : NULL; x && good; x = x->next) {
        Principal *p = principal_read(x, LEARNED_NOW);
        good = p;
        for (int i = 0; i < out->n && good; i++) good = !principal_same(out->v[i], p);
        if (p) vec_push(out, p);
    }
    if (!good) people_free(out);
    return good;
}
static const char WHO_PROPS[] = "[\"id\",\"name\",\"description\",\"email\"]";
// Whom the server names to an address. That these are all it does not prove, and nothing is given on the strength of it: the person sees every one of them, and says which. hidden: nobody may
// be looked up there
static bool people_named(Acc *a, Line *l, const Session *s, const char *email, People *out, bool *hidden, char err[ERR_TEXT]) {
    Req q;
    jmap_req_start(&q, s);
    const int c = jmap_req_open(&q, CAP_PRINCIPALS, "Principal/query");
    jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "email", email); jw_end_obj(&q.w);
    jw_kint(&q.w, "limit", s->max_get);
    jmap_req_close(&q);
    const int g = jmap_req_open(&q, CAP_PRINCIPALS, "Principal/get");
    jmap_req_ref(&q, "#ids", c, "Principal/query", "/ids");
    jw_key(&q.w, "properties"); jw_raw(&q.w, WHO_PROPS);
    jmap_req_close(&q);
    const Net n = jmap_ask_there(&q, a, l, s->auth);
    const Json *ids = json_get(jmap_req_result(&q, c, "Principal/query"), "ids"), *list = json_get(jmap_req_result(&q, g, "Principal/get"), "list");
    *hidden = n == NET_OK && str_eq(jmap_req_error(&q, c), "forbidden");
    const bool none = answers(ids) && !ids->len;
    const char *no = jmap_req_error(&q, c) ? jmap_req_error_text(&q, c) : jmap_req_error_text(&q, g);
    bool good = false;
    if (n != NET_OK) memcpy(err, q.err, ERR_TEXT);
    else if (!*hidden && (jmap_req_error(&q, c) || (!none && jmap_req_error(&q, g)))) snprintf(err, ERR_TEXT, tr("The server refused this: %.200s"), CLIP(no ? no : tr("no reason given"), 200));
    else if (!*hidden) {
        good = none || (answers(ids) && people_read(list, out) && out->n == ids->len); // asked for none, Stalwart 0.15 gives all
        for (const Json *x = good && !none ? ids->child : NULL; x && good; x = x->next) {
            bool there = false;
            for (int i = 0; i < out->n && x->type == J_STR; i++) there |= principal_is(out->v[i], x->str);
            good = there;
        }
        if (!good) people_free(out), snprintf(err, ERR_TEXT, "%s", unread()); // that is no word about whether there is anybody
    }
    jmap_req_free(&q);
    return good;
}
typedef struct { People who; Vec(Principal *) last; Vec(char *) at; } Noted; // of each, who he was in the newest note, and when that was
static void notes_take(const Json *list, Noted *v) { // an older one may have an address that is somebody else's by now
    for (const Json *x = list->child; x; x = x->next) {
        Principal *p = principal_read(json_get(x, "changedBy"), LEARNED_NOTE);
        const char *at = json_str(x, "created") ? json_str(x, "created") : "";
        for (int i = 0; i < v->who.n && p; i++) if (principal_same(p, v->who.v[i]) && (!v->last.v[i] || strcmp(at, v->at.v[i]) > 0)) {
            principal_drop(v->last.v[i]); free(v->at.v[i]);
            v->last.v[i] = principal_hold(p), v->at.v[i] = xstrdup(at);
        }
        principal_drop(p);
    }
}
static bool notes_read(Acc *a, HttpClient *h, const Session *s, Noted *to, char err[ERR_TEXT]) { // page by page, as all at once may be too many, until one brings nothing that is new
    Set seen = {0};
    bool good = true, more = true;
    for (int at = 0; good && more;) {
        Req q;
        jmap_req_start(&q, s);
        const int c = jmap_req_open(&q, CAP_PRINCIPALS, "ShareNotification/query");
        jw_kint(&q.w, "position", at); jw_kint(&q.w, "limit", s->max_get);
        jmap_req_close(&q);
        const int g = jmap_req_open(&q, CAP_PRINCIPALS, "ShareNotification/get");
        jmap_req_ref(&q, "#ids", c, "ShareNotification/query", "/ids");
        jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"created\",\"changedBy\"]");
        jmap_req_close(&q);
        const Net n = jmap_req_send(&q, a, h, s->auth);
        const Json *ids = json_get(jmap_req_result(&q, c, "ShareNotification/query"), "ids"), *list = json_get(jmap_req_result(&q, g, "ShareNotification/get"), "list");
        const char *no = jmap_req_error(&q, c);
        more = false;
        if (n != NET_OK) memcpy(err, q.err, ERR_TEXT), good = false;
        else if (str_eq(no, "forbidden") || str_eq(no, "unknownMethod")) {} // it has none
        else if (!answers(ids) || (ids->len && !answers(list))) good = false;
        else {
            for (const Json *x = ids->child; x; x = x->next) if (x->type == J_STR && !jmap_set_has(&seen, x->str)) jmap_set_add(&seen, x->str), more = true;
            if (ids->len) notes_take(list, to);
            at += ids->len;
        }
        jmap_req_free(&q);
    }
    jmap_set_free(&seen);
    return good;
}
// Those the server names to us although nobody may be looked up there: who shares something with us. It lets us ask for them by their id (Stalwart 1), says so in the notes
// about that (ShareNotification), or calls their account by the address they sign in with. What one of these has said counts by itself. False, with an err: not all of it was answered
static bool people_known(Acc *a, HttpClient *h, const Session *s, People *out, char err[ERR_TEXT]) {
    People who = {0};
    Noted rest = {0};
    bool good = true;
    for (int i = 0; i < s->all.n; i++) {
        bool known = s->all.v[i].ours || !s->all.v[i].person;
        for (int k = 0; k < who.n && !known; k++) known = principal_same(who.v[k], s->all.v[i].person);
        if (!known) vec_push(&who, s->all.v[i].person);
    }
    for (int at = 0; at < who.n; at += s->max_get) {
        Req q;
        const int k = MIN(who.n - at, s->max_get);
        jmap_req_start(&q, s);
        const int c = jmap_req_open(&q, CAP_PRINCIPALS, "Principal/get");
        jw_key(&q.w, "ids"); jw_arr(&q.w); for (int i = at; i < at + k; i++) principal_ask(who.v[i], &q.w);
        jw_end_arr(&q.w);
        jw_key(&q.w, "properties"); jw_raw(&q.w, WHO_PROPS);
        jmap_req_close(&q);
        const Net n = jmap_req_send(&q, a, h, s->auth);
        const Json *res = jmap_req_result(&q, c, "Principal/get"), *gone = json_get(res, "notFound");
        const bool no = n == NET_OK && str_eq(jmap_req_error(&q, c), "forbidden"); // that nobody may ask is an answer. Any other trouble is none, and says nothing about who there is
        People now = {0};
        const bool read = n == NET_OK && !no && people_read(json_get(res, "list"), &now);
        if (n != NET_OK) memcpy(err, q.err, ERR_TEXT);
        good &= no || read;
        for (int i = at; i < at + k; i++) {
            bool lost = false;
            const Principal *is = NULL;
            for (int x = 0; x < now.n; x++) if (principal_same(now.v[x], who.v[i])) is = now.v[x];
            for (const Json *x = gone ? gone->child : NULL; x; x = x->next) lost |= x->type == J_STR && principal_is(who.v[i], x->str);
            if (is && !lost) { vec_push(out, principal_hold(is)); continue; }
            good &= no || (!is && lost); // neither there nor not there, or both
            vec_push(&rest.who, who.v[i]); vec_push(&rest.last, NULL); vec_push(&rest.at, NULL);
        }
        people_free(&now);
        jmap_req_free(&q);
    }
    if (rest.who.n) {
        const bool noted = notes_read(a, h, s, &rest, err);
        good &= noted;
        for (int i = 0; i < rest.who.n; i++) {
            if (noted) vec_push(out, principal_hold(rest.last.v[i] ? rest.last.v[i] : rest.who.v[i])); // without the notes an address of his could be an old one
            principal_drop(rest.last.v[i]); free(rest.at.v[i]);
        }
    }
    vec_free(&rest.who); vec_free(&rest.last); vec_free(&rest.at);
    vec_free(&who);
    if (!good && !*err) snprintf(err, ERR_TEXT, "%s", unread());
    return good;
}
// Whoever that may be, as the server says it now: all whose own address this is, or the one whom it names although his own is another. Nobody with an err: it is not known
static void people_find(Acc *a, Line *l, const Session *s, const char *email, People *out, char err[ERR_TEXT]) {
    People all = {0};
    bool hidden, us = false, by_us = true;
    const bool named = people_named(a, l, s, email, &all, &hidden, err);
    if (!named && !hidden) return;
    if (hidden) people_known(a, l->http, s, &all, err); // what of it is known counts
    for (int i = 0; i < all.n; i++) if (is_theirs(all.v[i], email)) vec_push(out, principal_hold(all.v[i])); // "ana@x" also finds "mariana@x"
    if (!out->n && !hidden && all.n) { // a second address of theirs. Or it gives everybody when it finds nobody (Stalwart 0.15): then it gives the same to an address that nobody has, and that is no answer about this one
        People any = {0};
        Buf none = {0};
        char hex[25], why[ERR_TEXT] = "";
        u8 r[12];
        random_bytes(r, sizeof r);
        for (int i = 0; i < COUNT(r); i++) snprintf(hex + 2 * i, 3, "%02x", r[i]);
        buf_fmt(&none, "%s@%s", hex, domain_of(email));
        bool same = people_named(a, l, s, none.p, &any, &hidden, why) && any.n == all.n;
        hidden = false;
        for (int i = 0; i < all.n && same; i++) {
            same = false;
            for (int k = 0; k < any.n; k++) same |= principal_same(any.v[k], all.v[i]);
        }
        for (int i = 0; i < all.n && !same; i++) {
            by_us = principal_is(all.v[i], s->me);
            us |= by_us;
            if (!by_us && principal_address(all.v[i])) vec_push(out, principal_hold(all.v[i]));
        }
        people_free(&any);
        buf_free(&none);
    }
    if (out->n) *err = 0;
    else if (us) snprintf(err, ERR_TEXT, tr("For the address %.150s your mail server names only yourself."), email);
    else if (hidden && !*err) snprintf(err, ERR_TEXT, tr("Your mail server does not let people look each other up, and it names nobody with the address %.150s among those who share something with you. Whoever runs the server can allow it."), email);
    else if (!*err) snprintf(err, ERR_TEXT, tr("Your mail server names nobody with the address %.150s. You can share only with people there."), email);
    people_free(&all);
}
// The line was sure when the job began. Where it has been closed since, or somebody has looked anew who is there, the address has not left: it is looked again, and asked again. It is a
// question, so what was asked before may be asked twice. before: who answers now is another one than the job was meant for
static void people_sought(Acc *a, const Job *j, const Session *s, const char *email, People *out, bool *before, char err[ERR_TEXT]) {
    *before = false;
    for (int i = 0; i < 5; i++) {
        *err = 0;
        j->line->strange = false;
        people_find(a, j->line, s, email, out, err);
        if (!j->line->strange) return;
        people_free(out); // some of it may be missing
        pthread_mutex_lock(&a->mu);
        const bool there = looked_soon(a, j->line);
        *before = of_before(a, j);
        pthread_mutex_unlock(&a->mu);
        if (*before) snprintf(err, ERR_TEXT, "%s", tr("This address is with another mail server now, or another mailbox there."));
        if (*before || !there) return;
    }
}
static Principal *principal_of(Acc *a, const Job *j, const Session *s, const char *email) { // the same, remembered: for when somebody is busy
    Principal *p = NULL;
    People all = {0};
    char err[ERR_TEXT] = "";
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->principals.n && !p; i++) if (is_theirs(a->principals.v[i], email)) p = principal_hold(a->principals.v[i]);
    pthread_mutex_unlock(&a->mu);
    if (p) return p;
    bool before;
    people_sought(a, j, s, email, &all, &before, err);
    if (all.n == 1 && principal_now(all.v[0]) && is_theirs(all.v[0], email)) p = principal_hold(all.v[0]);
    people_free(&all);
    if (!p) return NULL;
    pthread_mutex_lock(&a->mu);
    vec_push(&a->principals, principal_hold(p));
    pthread_mutex_unlock(&a->mu);
    return p;
}
static void busy(Acc *a, Job *j) { // Principal/getAvailability, of JMAP for calendars
    Session *s = jmap_acc_session(a);
    Principal *who = s && s->account[CAP_PRINCIPALS] && s->account[CAP_AVAILABLE] ? principal_of(a, j, s, j->id) : NULL;
    bool told = false;
    if (who) {
        char t[24];
        Req q;
        jmap_req_start(&q, s);
        int c = jmap_req_open(&q, CAP_AVAILABLE, "Principal/getAvailability");
        jw_key(&q.w, "id"); principal_ask(who, &q.w);
        time_iso(t, j->from); jw_kstr(&q.w, "utcStart", t);
        time_iso(t, j->to); jw_kstr(&q.w, "utcEnd", t);
        jw_kbool(&q.w, "showDetails", false);
        jmap_req_close(&q);
        if (jmap_req_send(&q, a, j->http, s->auth) == NET_OK) {
            const Json *list = json_get(jmap_req_result(&q, c, "Principal/getAvailability"), "list");
            // Nothing found can also mean: not allowed to tell. Then a calendar that is here may know more
            if (list && list->type == J_ARR && list->len) { answer_busy(a, j, list); told = true; }
        }
        jmap_req_free(&q);
    }
    if (!told) answer_busy(a, j, NULL);
    principal_drop(who);
    jmap_session_drop(s);
}

// ── Sharing ─────────────────────────────────────────────────────
static const struct { Cap cap; const char *type; } SHARED[] = {[SHARE_BOX] = {CAP_MAIL, "Mailbox"}, [SHARE_CALENDAR] = {CAP_CALENDAR, "Calendar"}, [SHARE_BOOK] = {CAP_CONTACTS, "AddressBook"}};
// What "can read", "can read and change" and "can do everything" stand for: each right, and the least of them that has it.
// Not every server knows all of them, and it refuses those that it does not: only what stands in our own rights is given
// must: what the window promises in so many words (sharing.c, what_happens): where we have not got one of them that much is not offered. EITHER: to rename a calendar or an address book is
// offered only where we can (SHARE_RENAMES). Whatever else a server knows is neither offered nor given
typedef enum { MUST, WITH, EITHER } Need; // WITH: a part of those beside it, where the server knows it
static const struct { ShareKind kind; const char *right; int from; Need need; } RIGHTS[] = {
    {SHARE_BOX, "mayReadItems", SHARE_READ, MUST},
    {SHARE_BOX, "mayAddItems", SHARE_WRITE, MUST}, {SHARE_BOX, "mayRemoveItems", SHARE_WRITE, MUST}, {SHARE_BOX, "maySetSeen", SHARE_WRITE, MUST}, {SHARE_BOX, "maySetKeywords", SHARE_WRITE, MUST},
    {SHARE_BOX, "mayCreateChild", SHARE_ALL, MUST}, {SHARE_BOX, "mayRename", SHARE_ALL, MUST}, {SHARE_BOX, "mayDelete", SHARE_ALL, MUST}, {SHARE_BOX, "mayShare", SHARE_ALL, MUST},
    {SHARE_CALENDAR, "mayReadFreeBusy", SHARE_BUSY, WITH},
    {SHARE_CALENDAR, "mayReadItems", SHARE_READ, MUST},
    {SHARE_CALENDAR, "mayWriteAll", SHARE_WRITE, MUST}, {SHARE_CALENDAR, "mayWriteOwn", SHARE_WRITE, WITH}, {SHARE_CALENDAR, "mayUpdatePrivate", SHARE_WRITE, WITH}, {SHARE_CALENDAR, "mayRSVP", SHARE_WRITE, WITH},
    {SHARE_CALENDAR, "mayDelete", SHARE_ALL, MUST}, {SHARE_CALENDAR, "mayShare", SHARE_ALL, MUST}, {SHARE_CALENDAR, "maySetMetadata", SHARE_ALL, EITHER},
    {SHARE_BOOK, "mayRead", SHARE_READ, MUST},
    {SHARE_BOOK, "mayWrite", SHARE_WRITE, MUST},
    {SHARE_BOOK, "mayDelete", SHARE_ALL, MUST}, {SHARE_BOOK, "mayShare", SHARE_ALL, MUST}, {SHARE_BOOK, "maySetMetadata", SHARE_ALL, EITHER},
};
static void rights_write(JW *w, ShareKind kind, int may, bool renames, const Json *mine) { // each of which we know whether we have it
    jw_obj(w);
    for (int i = 0; i < COUNT(RIGHTS); i++) if (RIGHTS[i].kind == kind && json_get(mine, RIGHTS[i].right)) jw_kbool(w, RIGHTS[i].right, may >= RIGHTS[i].from && (RIGHTS[i].need != EITHER || renames));
    jw_end_obj(w);
}
static bool renames(const Json *mine) { return json_bool(mine, "maySetMetadata", false); }
static int rights_most(ShareKind kind, const Json *mine) { // that can be given as a whole; SHARE_NONE: not even reading
    int most = SHARE_ALL;
    for (int i = 0; i < COUNT(RIGHTS); i++) if (RIGHTS[i].kind == kind && RIGHTS[i].need != EITHER && RIGHTS[i].from != SHARE_BUSY && (RIGHTS[i].need == MUST || json_get(mine, RIGHTS[i].right)) && !json_bool(mine, RIGHTS[i].right, false)) most = MIN(most, RIGHTS[i].from - 1);
    return most < SHARE_READ ? SHARE_NONE : most;
}
static const char *reading(ShareKind kind) { return kind == SHARE_BOOK ? "mayRead" : "mayReadItems"; }
static const Json *right_in(const Json *has, const char *right) { // NULL: nothing is said of it, or not clearly
    const Json *is = NULL;
    for (const Json *x = has && has->type == J_OBJ ? has->child : NULL; x; x = x->next) if (str_eq(x->key, right)) { if (is) return NULL; is = x; }
    return is && is->type == J_BOOL ? is : NULL;
}
// Is that what `may` stands for, right by right? mine: our own, which say what rights there are at all. An object in which nothing stands, or not all of them, proves nothing
typedef enum { RIGHTS_SAME, RIGHTS_OTHER, RIGHTS_UNSAID } Same;
static Same rights_are(ShareKind kind, const Json *has, int may, const Json *mine) {
    bool unsaid = !right_in(has, kind == SHARE_CALENDAR && may == SHARE_BUSY ? "mayReadFreeBusy" : reading(kind));
    for (const Json *x = has && has->type == J_OBJ ? has->child : NULL; x; x = x->next) {
        int from = SHARE_OTHER;
        for (int i = 0; i < COUNT(RIGHTS); i++) if (RIGHTS[i].kind == kind && str_eq(RIGHTS[i].right, x->key)) from = RIGHTS[i].from;
        if (x->type != J_BOOL) unsaid = true;
        else if (x->b && may < from) return RIGHTS_OTHER; // more than that
    }
    for (int i = 0; i < COUNT(RIGHTS); i++) {
        const Json *is = right_in(has, RIGHTS[i].right);
        if (RIGHTS[i].kind != kind || RIGHTS[i].need == EITHER || (!is && RIGHTS[i].need != MUST && !json_get(mine, RIGHTS[i].right))) continue; // there is no such right, or it may be so or so
        if (!is) unsaid = true;
        else if (!is->b && may >= RIGHTS[i].from && !(RIGHTS[i].from == SHARE_BUSY && may > SHARE_BUSY)) return RIGHTS_OTHER; // less. Who sees the events sees the busy times too, whether it is said or not
    }
    return unsaid ? RIGHTS_UNSAID : RIGHTS_SAME;
}
static Same rights_kept(ShareKind kind, const Json *sent, const Json *has) { // are they what was sent? What we may do by now says nothing about that
    bool unsaid = !right_in(has, kind == SHARE_CALENDAR && !json_bool(sent, reading(kind), false) ? "mayReadFreeBusy" : reading(kind));
    for (const Json *x = has && has->type == J_OBJ ? has->child : NULL; x; x = x->next) if (x->type != J_BOOL) unsaid = true; else if (x->b && !json_bool(sent, x->key, false) && !(str_eq(x->key, "mayReadFreeBusy") && json_bool(sent, reading(kind), false))) return RIGHTS_OTHER;
    for (const Json *x = sent ? sent->child : NULL; x; x = x->next) {
        const Json *is = right_in(has, x->key);
        if (!is) unsaid = true;
        else if (x->b && !is->b && !(str_eq(x->key, "mayReadFreeBusy") && json_bool(sent, reading(kind), false))) return RIGHTS_OTHER; // who sees the events sees the busy times too
    }
    return unsaid ? RIGHTS_UNSAID : RIGHTS_SAME;
}
static int rights_read(ShareKind kind, const Json *has, const Json *mine) { // SHARE_OTHER unless it is one of them to the last right
    for (int may = kind == SHARE_CALENDAR ? SHARE_BUSY : SHARE_READ; may <= SHARE_ALL; may++) if (rights_are(kind, has, may, mine) == RIGHTS_SAME) return may;
    return SHARE_OTHER;
}
// As it is now: our own rights, and who has which. Each of them once, and by a name that can be one. The caller frees q
static Net share_look(Acc *a, const Job *j, const Session *s, Req *q, const Principal *who, const Json **mine, const Json **with, char err[ERR_TEXT]) {
    const ShareKind kind = (ShareKind)j->to;
    char get[40];
    snprintf(get, sizeof get, "%s/get", SHARED[kind].type);
    jmap_req_start(q, s);
    const int c = jmap_req_get(q, SHARED[kind].cap, SHARED[kind].type, (const char *const[]){j->id}, 1, "[\"id\",\"myRights\",\"shareWith\"]");
    int again = -1;
    if (who) { // and is that still the one who was shown?
        again = jmap_req_open(q, CAP_PRINCIPALS, "Principal/get");
        jw_key(&q->w, "ids"); jw_arr(&q->w); principal_ask(who, &q->w); jw_end_arr(&q->w);
        jw_key(&q->w, "properties"); jw_raw(&q->w, "[\"id\",\"name\",\"description\",\"email\"]");
        jmap_req_close(q);
    }
    const Net n = jmap_req_send(q, a, j->http, s->auth);
    if (n != NET_OK) { memcpy(err, q->err, ERR_TEXT); return n; }
    const Json *res = jmap_req_result(q, c, get), *it = json_path(res, "list/0");
    if (!res && !jmap_req_error(q, c)) snprintf(err, ERR_TEXT, "%s", unread());
    else if (!res) snprintf(err, ERR_TEXT, tr("The server refused this: %.200s"), CLIP(jmap_req_error_text(q, c) ? jmap_req_error_text(q, c) : tr("no reason given"), 200));
    else if (jmap_said_gone(res, j->id)) snprintf(err, ERR_TEXT, "%s", tr("This is no longer on the server."));
    else {
        *mine = json_get(it, "myRights"), *with = json_get(it, "shareWith");
        bool good = json_get(res, "list")->len == 1 && str_eq(json_str(it, "id"), j->id) && right_in(*mine, reading(kind)) && jmap_shares_read(*with);
        for (const Json *x = good ? (*mine)->child : NULL; x; x = x->next) good &= right_in(*mine, x->key) != NULL;
        for (const Json *x = good && (*with)->type == J_OBJ ? (*with)->child : NULL; x && good; x = x->next) {
            int times;
            Principal *p = principal_read(x, LEARNED_LISTED);
            good = principal_entry(p, *with, &times) && times == 1;
            principal_drop(p);
        }
        if (good && who && !(str_eq(jmap_req_error(q, again), "forbidden") && !principal_now(who))) {
            People is = {0};
            good = people_read(json_get(jmap_req_result(q, again, "Principal/get"), "list"), &is);
            if (principal_now(who)) good &= is.n == 1 && principal_same(is.v[0], who) && str_ieq(principal_address(is.v[0]), principal_address(who));
            else good &= !is.n || (is.n == 1 && principal_same(is.v[0], who) && (!principal_address(who) || str_ieq(principal_address(is.v[0]), principal_address(who))));
            people_free(&is);
        }
        if (good) return NET_OK;
        snprintf(err, ERR_TEXT, "%s", unread());
    }
    return NET_REFUSED;
}
// What others may do is not sent, so nothing that was taken back meanwhile, here or by another program, comes again. ifInState would not do instead: Stalwart 0.15 heeds it
// for mailboxes only
static Net share_put(Acc *a, const Job *j, const Session *s, const char *rights, const char *state, bool *form, bool *moved, bool *sent, char err[ERR_TEXT]) { // state: only while it is still that; moved: it is not
    char set[40];
    Order q;
    snprintf(set, sizeof set, "%s/set", SHARED[j->to].type);
    jmap_req_start(&q, s);
    const int c = jmap_order_open(&q, SHARED[j->to].cap, set);
    if (state) jw_kstr(&q.w, "ifInState", state);
    jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, j->id); jw_obj(&q.w); principal_patch(j->who, &q.w, rights); jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    Net n = jmap_order_send(&q, a, j->line, s->auth);
    const Json *done = jmap_req_result(&q, c, set), *bad = json_get(json_get(done, "notUpdated"), j->id);
    const char *type = json_str(bad, "type");
    *moved = n == NET_OK && str_eq(jmap_req_error(&q, c), "stateMismatch");
    *form = str_eq(type, "invalidProperties") || str_eq(type, "invalidPatch");
    *sent = n == NET_OK ? !bad && (done || !jmap_req_error(&q, c)) : !q.not_done; // it is done, or nobody knows
    if (n != NET_OK && j->line->bar) snprintf(err, ERR_TEXT, "%s", tr("Your mail server does not let Fosta make sure that this reaches the right mailbox. Nothing was shared.")); // the dialog waits for nothing: it is not kept
    else if (n != NET_OK) memcpy(err, q.err, ERR_TEXT);
    else if (bad) { n = NET_REFUSED; jmap_set_error_text(bad, err); }
    else if (!done && jmap_req_error(&q, c)) { n = NET_REFUSED; snprintf(err, ERR_TEXT, tr("The server refused this: %.200s"), CLIP(jmap_req_error_text(&q, c) ? jmap_req_error_text(&q, c) : tr("no reason given"), 200)); }
    jmap_req_free(&q);
    return n; // also where the answer was none: what became of it is looked at in any case
}
static const char *no_more(void) { return tr("You may not share this any more, so nothing was changed."); }
static Net share_once(Acc *a, const Job *j, const Session *s, Buf *what, bool *moved, bool *sent, bool *gone, char err[ERR_TEXT]) {
    Req q;
    const Json *mine = NULL, *with = NULL;
    bool form = false;
    const bool gives = j->from >= 0;
    const int may = gives ? (int)j->from & (SHARE_RENAMES - 1) : 0;
    char get[40];
    int times = 0;
    *moved = false;
    Net n = share_look(a, j, s, &q, gives && principal_address(j->who) ? j->who : NULL, &mine, &with, err);
    if (n == NET_OK && !json_bool(mine, "mayShare", false)) n = NET_REFUSED, snprintf(err, ERR_TEXT, "%s", no_more());
    if (n == NET_OK) principal_entry(j->who, with, &times);
    if (n == NET_OK && !times && (!gives || j->from & SHARE_THERE)) { // somebody has taken them out meanwhile, and nobody lets them in again by changing what they may do
        *gone = true;
        jmap_req_free(&q);
        return NET_OK;
    }
    if (n == NET_OK && gives && (rights_most((ShareKind)j->to, mine) < MAX(may, SHARE_READ) || (may == SHARE_BUSY && !json_bool(mine, "mayReadFreeBusy", false)) || (may == SHARE_ALL && j->to != SHARE_BOX && !(j->from & SHARE_RENAMES) != !renames(mine)))) n = NET_REFUSED, snprintf(err, ERR_TEXT, "%s", tr("The server does not allow this."));
    if (n == NET_OK && gives) { JW w = {0}; rights_write(&w, (ShareKind)j->to, may, j->from & SHARE_RENAMES, mine); *what = w.b; } else buf_str(what, "null");
    snprintf(get, sizeof get, "%s/get", SHARED[j->to].type);
    char *state = (!gives || j->from & SHARE_THERE) && json_str(jmap_req_result(&q, 0, get), "state") ? xstrdup(json_str(jmap_req_result(&q, 0, get), "state")) : NULL;
    jmap_req_free(&q);
    if (n == NET_OK) n = share_put(a, j, s, what->p, state, &form, moved, sent, err);
    free(state);
    if (n == NET_REFUSED && form && principal_digits(j->who)) snprintf(err, ERR_TEXT, "%s", tr("Your mail server does not take this change for this one person, so nothing was changed. Whoever runs the server can make it.")); // Stalwart 0.15 takes a name of digits only for a place in a list. Written in any other way it could be somebody else's
    return n;
}
static Net share_change(Acc *a, const Job *j, const Session *s, Buf *what, bool *sent, bool *gone, char err[ERR_TEXT]) { // what: the rights that were sent; gone: whom it was about does not stand there any more
    bool moved = true;
    Net n = NET_OK;
    for (int i = 0; i < 5 && moved && !*gone; i++) { // where something has changed since the look nothing is written, and it is looked at again. Stalwart 0.15 heeds that for mailboxes only
        *err = 0;
        buf_free(what); // of the look before
        n = share_once(a, j, s, what, &moved, sent, gone, err);
    }
    return n;
}
static bool not_for(const Acc *a, const Session *s, const Principal *p, char err[ERR_TEXT]) { // it is ours, or theirs, already
    if (principal_is(p, s->me)) { snprintf(err, ERR_TEXT, "%s", a->parent ? tr("This is your own address.") : tr("This is yours already.")); return true; }
    for (int i = 0; i < s->all.n && a->parent; i++) if (str_eq(s->all.v[i].jid, a->jid) && principal_same(s->all.v[i].person, p)) { snprintf(err, ERR_TEXT, "%s", tr("It belongs to them already.")); return true; }
    return false;
}
static void people_of(Acc *a, const Job *j, const Session *s, const Json *with, People *out) { // whom the server names of those who see it
    Req q;
    char why[ERR_TEXT] = "";
    People known = {0};
    jmap_req_start(&q, s);
    const int c = jmap_req_open(&q, CAP_PRINCIPALS, "Principal/get");
    jw_key(&q.w, "ids"); jw_arr(&q.w); for (const Json *x = with->child; x; x = x->next) jw_str(&q.w, x->key);
    jw_end_arr(&q.w);
    jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"name\",\"description\",\"email\"]");
    jmap_req_close(&q);
    if (jmap_req_send(&q, a, j->http, s->auth) == NET_OK) people_read(json_get(jmap_req_result(&q, c, "Principal/get"), "list"), out);
    jmap_req_free(&q);
    if (out->n < with->len) people_known(a, j->http, s, &known, why);
    for (int i = 0; i < known.n; i++) vec_push(out, principal_hold(known.v[i])); // some of them it does not name to us
    people_free(&known);
}
static void share(Acc *a, Job *j) {
    const ShareKind kind = (ShareKind)j->to;
    Session *s = jmap_acc_session(a);
    char err[ERR_TEXT] = "";
    Net n = NET_OK;
    bool sent = false, gone = false; // gone: it was not written, as whom it was about does not stand there any more
    Buf what = {0};
    if (!s || !s->account[CAP_PRINCIPALS] || !s->account[SHARED[kind].cap]) { n = NET_REFUSED; snprintf(err, sizeof err, "%s", tr("This cannot be shared.")); }
    if (n == NET_OK && j->name) { // who that is, and no more
        People all = {0};
        Post *post = jmap_post_new(a, run_share);
        bool before;
        people_sought(a, j, s, j->name, &all, &before, err);
        for (int i = 0; i < all.n; i++) if (!not_for(a, s, all.v[i], err)) vec_push(&post->shares, ((Share){.who = principal_hold(all.v[i])}));
        people_free(&all);
        answer_share(post, j, post->shares.n ? SHARES_FOUND : SHARES_NONE, 0, 0, post->shares.n ? NULL : *err ? err : tr("The server did not answer."));
        jmap_session_drop(s);
        return;
    }
    if (n == NET_OK && j->who && not_for(a, s, j->who, err)) n = NET_REFUSED;
    for (int i = 0; n == NET_OK && j->who && i < 5; i++) { // nothing has left: it is looked who is there, and it goes again
        j->line->strange = false;
        n = share_change(a, j, s, &what, &sent, &gone, err);
        if (n != NET_OFFLINE || sent || !j->line->strange) break;
        pthread_mutex_lock(&a->mu);
        const bool there_ = looked_soon(a, j->line), before = of_before(a, j);
        pthread_mutex_unlock(&a->mu);
        if (before) n = NET_REFUSED, snprintf(err, sizeof err, "%s", tr("This address is with another mail server now, or another mailbox there.")); // who answers now has another thing under this name
        else if (there_ && i < 4) n = NET_OK;
    }
    if (n == NET_OK || sent) { // and what the server has now
        Req q;
        const Json *mine = NULL, *with = NULL;
        const int asked = jmap_share_asks(a, kind, j->id); // what the sync hears from now on is newer
        n = share_look(a, j, s, &q, NULL, &mine, &with, err);
        if (n == NET_OK) {
            People people = {0};
            Post *post = jmap_post_new(a, run_share);
            if (with->type == J_OBJ && with->child) people_of(a, j, s, with, &people);
            for (const Json *x = with->type == J_OBJ ? with->child : NULL; x; x = x->next) {
                Principal *p = NULL;
                for (int i = 0; i < people.n && !p; i++) if (principal_is(people.v[i], x->key)) p = principal_hold(people.v[i]);
                if (!p) p = principal_read(x, LEARNED_LISTED);
                vec_push(&post->shares, ((Share){p, rights_read(kind, x, mine), a->parent && principal_is(p, s->me)}));
            }
            people_free(&people);
            const bool stuck = !json_bool(mine, "mayShare", false);
            const char *but = gone && j->from >= 0 ? tr("They do not stand here any more, so nothing was changed.") : stuck ? tr("You may not share this any more.") : NULL;
            post->x = stuck;
            if (j->who && !gone) { // it said yes: is it so? Also where the right to share has gone since
                int times;
                const Json *has = principal_entry(j->who, with, &times);
                Arena arena = {0};
                const Same is = j->from < 0 ? times ? RIGHTS_OTHER : stuck ? RIGHTS_UNSAID : RIGHTS_SAME : rights_kept(kind, json_parse(&arena, what.p, what.n), has);
                arena_free(&arena);
                but = is == RIGHTS_SAME ? stuck ? tr("This is done. But you may not share this any more.") : NULL : is == RIGHTS_OTHER ? tr("The server has not done this as it was asked to. Below is what it has now.") : tr("The change was sent, but the server does not say clearly what it allows now. Look again in a moment.");
            }
            post->flag = renames(mine);
            answer_share(post, j, SHARES_LIST, rights_most(kind, mine), asked, but);
        }
        else jmap_share_newest(a, asked);
        jmap_req_free(&q);
    }
    if (n != NET_OK && sent) snprintf(err, sizeof err, "%s", tr("The change was sent to the server, but it is not known what became of it. Look again in a moment."));
    if (n != NET_OK) {
        Post *post = jmap_post_new(a, run_share);
        post->flag = sent;
        answer_share(post, j, SHARES_NONE, 0, 0, *err ? err : tr("The server did not answer."));
    }
    buf_free(&what);
    jmap_session_drop(s);
}

// ── The pool of an account ──────────────────────────────────────
static bool cached(Acc *a, Job *j) { // answers from the disk if it can
    char key[300];
    Buf b = {0};
    bool ok = false;
    if (j->type == JOB_BODY) {
        jmap_body_key(a, j->id, key);
        if ((ok = jmap_cache_get(key, &b) && !memmem(b.p, b.n, "\"isTruncated\":true", 18))) answer_body(a, j->id, b.p, b.n);
    } else if (j->type == JOB_BLOB) {
        if (str_starts(j->id, KEPT_BLOB)) { // of a draft that waits, or waited until a moment ago
            char *there = jmap_ref_find(a, j->id);
            if (there) { free(j->id); j->id = there; } else ok = jmap_kept_get(j->id + strlen(KEPT_BLOB), &b);
        }
        ok = ok || (j->copy && jmap_kept_get(j->copy, &b)); // brought here before the draft that had it went (drafts_leave)
        const char *store = *j->whose == '?' ? "" : *j->whose ? j->whose : NULL;
        jmap_blob_key(a, store, j->id, key);
        ok = ok || (j->shown || !store ? kept_to_see(a, store, j->id, &b) : jmap_cache_get(key, &b));
        if (ok) answer_blob(j, &b, NULL);
        else if ((ok = str_starts(j->id, KEPT_BLOB KEPT_BACK))) answer_blob(j, NULL, tr("This file is no longer there.")); // a copy of ours: no server knows that name
    } else if (j->type == JOB_PHOTO) {
        if (j->data.n) photo_show(a, j, NULL);
        else if (jmap_photo_kept(a, j->name, &b)) photo_show(a, j, &b);
        ok = j->data.n || b.n;
    }
    buf_free(&b);
    return ok;
}
static bool is_slow(const Job *j) { return j->type != JOB_BODY; }
static bool patient(const Job *j) { return j->type == JOB_PHOTO || j->type == JOB_IMPORT; } // it waits for a connection as long as it takes: nobody asks for it a second time
static bool gives(const Job *j) { return j->type == JOB_IMPORT || j->type == JOB_SHARE || j->type == JOB_UPLOAD || j->type == JOB_BUSY; } // it changes something there, or tells the server something: a file, an address
static bool may_go(const Acc *a) { return a->ses && a->here; } // under mu. By an id that names another letter there nothing is read
static bool of_before(const Acc *a, const Job *j) { return *j->whose == '?' ? *a->whose_were : *j->whose && strstr(a->whose_were, j->whose); } // under mu: its ids are those of the server that was behind this address before. "?": of a version that did not write that down
// Who answers over the connection of this thread? The worker asks, over this very one, and has it for itself until it takes `lend` away: also when all of it ends, for it may be in the middle of
// a question. l->need: for what. Under mu
static bool looked_over(Acc *a, Line *l) {
    while (a->ses && !atomic_load(&a->stop) && !a->worker_done) {
        pthread_mutex_unlock(&a->mu);
        const bool there = jmap_line_there(a, l);
        pthread_mutex_lock(&a->mu);
        if (there) return true;
        if (l->tried) return l->tried = false;
        while (a->lend && !atomic_load(&a->stop)) pthread_cond_wait(&a->slot, &a->mu);
        if (atomic_load(&a->stop) || a->worker_done) break;
        a->lend = l, l->tried = true;
        pthread_cond_signal(&a->wake);
        while (a->lend == l) pthread_cond_wait(&a->slot, &a->mu);
    }
    return false;
}
// The same for somebody who looks at the screen. That look goes over the same line, and is lost with it, or the worker rests for a second after some trouble: that is no reason to say that
// there is no connection. So for some seconds it is tried again. Under mu
static bool looked_soon(Acc *a, Line *l) {
    enum { PATIENCE = 4 };
    for (const double end = now_s() + PATIENCE;;) {
        l->tried = false;
        const bool there = looked_over(a, l);
        l->tried = false;
        if (there || now_s() > end || atomic_load(&a->stop) || a->worker_done) return there;
        pthread_mutex_unlock(&a->mu);
        nanosleep(&(struct timespec){0, 200000000}, NULL);
        pthread_mutex_lock(&a->mu);
    }
}
static Job *job_take(Acc *a) { // under mu; NULL: nothing this thread may do now
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < a->jobs.n; i++) {
            Job *j = a->jobs.v[i];
            if ((j->type == JOB_AHEAD ? 2 : is_slow(j)) != pass) continue; // what somebody is waiting to read goes first, and last what nobody has asked for
            if (pass == 2 && a->busy_slow) continue;
            if (is_slow(j) && a->busy_slow >= COUNT(a->pool) - 1) continue; // and never waits behind large files
            if (j->looked && !may_go(a)) continue;
            if (now_s() < j->not_before || (j->type == JOB_IMPORT && now_s() < a->imports_at)) continue;
            vec_del(&a->jobs, i);
            if (j->type == JOB_UPLOAD) vec_push(&a->uploading, j->user);
            return j;
        }
    return NULL;
}
static void upload_ends(Acc *a, const Job *j) { // under mu
    for (int i = a->uploading.n; i-- > 0;) if (a->uploading.v[i] == j->user) vec_del(&a->uploading, i);
    for (int i = a->unwanted.n; i-- > 0;) if (a->unwanted.v[i] == j->user) vec_del(&a->unwanted, i);
}
static void job_run(Acc *a, Job *j) {
    char err[ERR_TEXT] = "";
    if (!j->looked && cached(a, j)) { job_free(j); return; }
    pthread_mutex_lock(&a->mu);
    bool on = may_go(a), no_hope = !a->ses && !patient(j) && (a->why || j->type == JOB_AHEAD);
    if (on && gives(j)) {
        const bool there = j->type == JOB_SHARE ? looked_soon(a, j->line) : looked_over(a, j->line);
        j->line->tried = false;
        on = there;
        if (!there) j->not_before = now_s() + 2; // no answer just now
        if (!there && j->type == JOB_SHARE) { // who shares something looks at the screen
            pthread_mutex_unlock(&a->mu);
            fail(a, j, "");
            job_free(j);
            return;
        }
        no_hope = !a->ses && !patient(j) && a->why; // meanwhile
    }
    if (on && of_before(a, j)) {
        pthread_mutex_unlock(&a->mu);
        const char *why = tr("This address is with another mail server now, or another mailbox there.");
        if (j->type == JOB_SHARE) answer_share(jmap_post_new(a, run_share), j, SHARES_NONE, 0, 0, why); else fail(a, j, why);
        job_free(j);
        return;
    }
    if (no_hope && j->type == JOB_UPLOAD && !j->looked && now_s() >= a->tried_now + 3) { // the reason may be an old one: it is tried now, and what comes of that is said (jmap_jobs_fail)
        a->try_now = true, a->tried_now = now_s();
        no_hope = false;
        pthread_cond_signal(&a->wake);
    }
    if (no_hope) snprintf(err, sizeof err, "%s", a->why ? a->why : "");
    if (!on && !no_hope) { // wait for the connection
        j->looked = true;
        if (j->type == JOB_UPLOAD) upload_ends(a, j);
        vec_push(&a->jobs, j);
        pthread_mutex_unlock(&a->mu);
        return;
    }
    // Several letters of a conversation in one go
    Vec(Job *) more = {0};
    if (j->type == JOB_BODY && on)
        for (int i = 0; i < a->jobs.n && more.n < 15;) {
            if (a->jobs.v[i]->type != JOB_BODY) { i++; continue; }
            vec_push(&more, a->jobs.v[i]);
            vec_del(&a->jobs, i);
        }
    pthread_mutex_unlock(&a->mu);
    if (no_hope) {
        pthread_mutex_lock(&a->mu);
        if (j->type == JOB_UPLOAD) upload_ends(a, j);
        pthread_mutex_unlock(&a->mu);
        fail(a, j, err);
    }
    else switch (j->type) {
    case JOB_BODY: {
        const char *ids[16] = {j->id};
        int n = 1;
        for (int i = 0; i < more.n; i++) if (more.v[i]->looked || !cached(a, more.v[i])) ids[n++] = more.v[i]->id;
        if (!jmap_bodies_fetch(a, j->http, ids, n, true)) {} // every one of them has been answered
        for (int i = 0; i < more.n; i++) job_free(more.v[i]);
        break;
    }
    case JOB_BLOB: {
        Buf b = {0};
        bool gone = false, ok = jmap_download_or(a, j->http, j->id, j->name, j->mime, &b, &gone, err);
        char *now = gone ? jmap_file_now(a, j->mark) : NULL; // the copy of a draft on this computer may say the name in the version before, after a sudden end (1005)
        if (now) ok = jmap_download_or(a, j->http, now, j->name, j->mime, &b, &gone, err);
        free(now);
        ok = ok || (gone && j->copy && jmap_kept_get(j->copy, &b)); // its draft has just gone, and before that the copy came
        answer_blob(j, ok ? &b : NULL, ok ? NULL : err);
        buf_free(&b);
        break;
    }
    case JOB_UPLOAD: {
        char *blob = NULL, store[17];
        Upload u = {a, j};
        jmap_store_now(a, store);
        Net n = jmap_upload_file(a, j->line, j->data.p, j->data.n, j->mime, upload_progress, &u, &blob, err);
        const bool again = n == NET_OFFLINE && j->line->strange && ++j->strange < 5;
        pthread_mutex_lock(&a->mu);
        upload_ends(a, j); // before the answer: then its user may be gone
        const bool barred = n == NET_OFFLINE && j->line->bar; // as without a connection: whoever does not want to wait for it sends the letter, and the file goes up with that
        if (barred) j->not_before = now_s() + 10;
        if (again || barred) j->looked = true, vec_push(&a->jobs, j); // nothing has left: it is looked who is there, and it goes again
        pthread_mutex_unlock(&a->mu);
        if (again || barred) return;
        if (n == NET_OK) {
            // Kept, so that it can go up again if the server forgets it before the letter is sent
            char key[300];
            jmap_blob_key(a, store, blob, key);
            jmap_cache_put(key, j->data.p, j->data.n);
            answer_upload(j, blob, NULL, 1);
        } else answer_upload(j, NULL, err, 0);
        free(blob);
        break;
    }
    case JOB_AHEAD: { Buf b = {0}; jmap_download(a, j->http, j->id, NULL, NULL, &b, err); buf_free(&b); break; }
    case JOB_SOURCE: source(a, j); break;
    case JOB_BRING: jmap_bring_read(a, j->http, j->gen, j->uid, j->id, j->name); break;
    case JOB_IMPORT:
        if (import(a, j)) break;
        pthread_mutex_lock(&a->mu); // later once more
        vec_push(&a->jobs, j);
        pthread_mutex_unlock(&a->mu);
        return;
    case JOB_PHOTO: photo(a, j); break;
    case JOB_BUSY: busy(a, j); break;
    case JOB_SHARE: share(a, j); break;
    default: break;
    }
    vec_free(&more);
    job_free(j);
}
static void *pool_main(void *user) {
    Acc *a = user;
    HttpClient *h = http_new();
    Line line = {.http = h};
    jmap_acc_client(a, h, true);
    pthread_mutex_lock(&a->mu);
    while (!atomic_load(&a->stop)) {
        Job *j = job_take(a);
        if (!j) {
            double rest = INFINITY; // until the next try of those that wait for one
            for (int i = 0; i < a->jobs.n; i++) {
                const Job *w = a->jobs.v[i];
                const double at = MAX(w->not_before, w->type == JOB_IMPORT ? a->imports_at : 0) - now_s();
                if (at > -2) rest = MIN(rest, at);
            }
            const bool later = rest < INFINITY;
            const double when = now_s() + (later ? MAX(rest, 0) : 0) + .02; // by the clock that a->job has, see jmap.c
            const struct timespec until = {(time_t)when, (long)((when - floor(when)) * 1e9)};
            a->idle++;
            if (later) pthread_cond_timedwait(&a->job, &a->mu, &until); else pthread_cond_wait(&a->job, &a->mu);
            a->idle--;
            continue;
        }
        bool slow = is_slow(j);
        a->busy_slow += slow;
        pthread_mutex_unlock(&a->mu);
        j->http = h, j->line = &line;
        line.bar = BAR_NONE, line.strange = false;
        job_run(a, j);
        pthread_mutex_lock(&a->mu);
        a->busy_slow -= slow;
        if (slow) pthread_cond_signal(&a->job);
    }
    pthread_mutex_unlock(&a->mu);
    jmap_acc_client(a, h, false);
    jmap_line_free(&line);
    http_free(h);
    return NULL;
}
static void job_add(Acc *a, Job *j) {
    pthread_mutex_lock(&a->mu);
    vec_push(&a->jobs, j);
    if (a->jobs.n > a->idle && a->threads < COUNT(a->pool) && !pthread_create(&a->pool[a->threads], NULL, pool_main, a)) a->threads++;
    pthread_cond_signal(&a->job);
    pthread_mutex_unlock(&a->mu);
}
void jmap_jobs_fail(Acc *a, const char *why) {
    Vec(Job *) out = {0};
    pthread_mutex_lock(&a->mu);
    for (int i = a->jobs.n; i-- > 0;) if (a->jobs.v[i]->looked && !patient(a->jobs.v[i])) { vec_push(&out, a->jobs.v[i]); vec_del(&a->jobs, i); }
    pthread_mutex_unlock(&a->mu);
    while (out.n--) { fail(a, out.v[out.n], why); job_free(out.v[out.n]); }
    vec_free(&out);
}
void jmap_jobs_free(Acc *a, bool tell) {
    for (int i = 0; i < a->jobs.n; i++) {
        if (tell) fail(a, a->jobs.v[i], tr("This account is no longer here."));
        job_free(a->jobs.v[i]);
    }
    a->jobs.n = 0;
}
static Job *job_new(JobType t, const char *id, const char *name, const char *mime) {
    Job *j = xcalloc(1, sizeof *j);
    j->type = t;
    j->id = id ? xstrdup(id) : NULL;
    j->name = name ? xstrdup(name) : NULL;
    j->mime = mime ? xstrdup(mime) : NULL;
    return j;
}
void jmap_job_body(Acc *a, const char *jid) { job_add(a, job_new(JOB_BODY, jid, NULL, NULL)); }
void jmap_job_blob(Acc *a, const char *blob, const char *name, const char *type, bool shown, BlobFn fn, void *user) {
    Job *j = job_new(JOB_BLOB, blob, name, type);
    j->shown = shown;
    memcpy(j->whose, a->whose_seen, sizeof j->whose);
    j->fn.blob = fn;
    j->user = user;
    job_add(a, j);
}
void jmap_job_file(Acc *a, const Draft *d, int file, BlobFn fn, void *user) {
    const OutFile *f = &d->files.v[file];
    Job *j = job_new(JOB_BLOB, f->blob, f->name ? f->name : "", f->type ? f->type : "application/octet-stream");
    if (!str_starts(f->blob, "#")) snprintf(j->whose, sizeof j->whose, "%s", *f->store ? f->store : "?"); // not that of now: the letter may have been open for days
    char copy[80];
    j->fn.blob = fn;
    j->user = user;
    if (f->mark && *d->letter) engine_back_name(d->letter, f->mark, copy), j->copy = xstrdup(copy);
    j->mark = f->mark ? xstrdup(f->mark) : NULL;
    job_add(a, j);
}
void jmap_job_source(Acc *a, const char *jid, BlobFn fn, void *user) {
    Job *j = job_new(JOB_SOURCE, jid, NULL, NULL);
    memcpy(j->whose, a->whose_seen, sizeof j->whose);
    j->fn.blob = fn;
    j->user = user;
    job_add(a, j);
}
void jmap_job_bring(Acc *a, u64 gen, u64 uid, const char *jid, const char *json) {
    Job *j = job_new(JOB_BRING, jid, json, NULL);
    j->gen = gen, j->uid = uid;
    job_add(a, j);
}
void jmap_job_share(Acc *a, ShareKind kind, const char *id, const char *address, const Principal *who, int may, ShareFn fn, void *user) {
    Job *j = job_new(JOB_SHARE, id, address, NULL);
    j->who = principal_hold(who);
    memcpy(j->whose, a->whose_seen, sizeof j->whose);
    j->from = may;
    j->to = kind;
    j->fn.share = fn;
    j->user = user;
    job_add(a, j);
}
void jmap_job_busy(Acc *a, const char *email, i64 from, i64 to, BusyFn fn, void *user) {
    Job *j = job_new(JOB_BUSY, email, NULL, NULL);
    j->from = from;
    j->to = to;
    j->fn.busy = fn;
    j->user = user;
    job_add(a, j);
}
void jmap_job_photo(Acc *a, const char *contact, const char *blob, const char *type) { job_add(a, job_new(JOB_PHOTO, contact, blob, type)); }
void jmap_job_photo_here(Acc *a, const char *contact, const char *src, const char *b64) {
    Job *j = job_new(JOB_PHOTO, contact, src, NULL);
    buf_str(&j->data, b64);
    job_add(a, j);
}
void jmap_job_upload_stop(Acc *a, void *user) {
    Job *waiting = NULL;
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->jobs.n && !waiting; i++) if (a->jobs.v[i]->type == JOB_UPLOAD && a->jobs.v[i]->user == user) { waiting = a->jobs.v[i]; vec_del(&a->jobs, i); }
    for (int i = 0; i < a->uploading.n && !waiting; i++) if (a->uploading.v[i] == user) { vec_push(&a->unwanted, user); break; } // else it is over
    pthread_mutex_unlock(&a->mu);
    if (!waiting) return;
    fail(a, waiting, tr("Cancelled."));
    job_free(waiting);
}
void jmap_job_upload(Acc *a, const void *p, size_t n, const char *type, void (*fn)(const char *, const char *, float, void *), void *user) {
    Job *j = job_new(JOB_UPLOAD, NULL, NULL, type);
    buf_add(&j->data, p, n);
    j->fn.upload = fn;
    j->user = user;
    job_add(a, j);
}
void jmap_jobs_import_stop(Acc *a, bool (*unwanted)(void *)) { // all in one go: there may be very many
    Vec(Job *) out = {0};
    pthread_mutex_lock(&a->mu);
    int k = 0;
    for (int i = 0; i < a->jobs.n; i++) {
        Job *j = a->jobs.v[i];
        // One that may have arrived is asked for first, and goes to the trash then. Every other job stays: it may be a letter that is being opened (840)
        if (j->type == JOB_IMPORT && !j->sent && unwanted(j->user)) vec_push(&out, j);
        else a->jobs.v[k++] = j;
    }
    a->jobs.n = k;
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < out.n; i++) job_free(out.v[i]);
    vec_free(&out);
}
void jmap_job_import(Acc *a, const void *p, size_t n, const char *box, const ImportAs *as, ImportFn fn, void *user) {
    Job *j = job_new(JOB_IMPORT, as->mid, box, NULL);
    if (box && *box && *box != '#') memcpy(j->whose, a->whose_seen, sizeof j->whose); // "#inbox" is one there, too
    j->as = *as, j->as.mid = NULL;
    buf_add(&j->data, p, n);
    j->fn.import = fn;
    j->user = user;
    job_add(a, j);
}

// ── The web: pictures in letters, unsubscribing, setting up ─────
static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    Vec(Job *) jobs;
    pthread_t thread[3];
    HttpClient *client[3];
    int threads, idle, ended;
    bool stop;
} web = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER};

// A letter must not make us knock at machines of the home network
static bool public_host(const char *url) {
    Url u;
    if (!url_parse(url, &u)) return false;
    int a, b, c, d, n = 0;
    bool ok = !str_ieq(u.host, "localhost") && !str_ends(u.host, ".localhost") && !str_ends(u.host, ".local") && !str_ends(u.host, ".internal") && strchr(u.host, '.') &&
              !strchr(u.host, ':');
    if (sscanf(u.host, "%3d.%3d.%3d.%3d%n", &a, &b, &c, &d, &n) == 4 && !u.host[n])
        ok = !(a == 0 || a == 10 || a == 127 || a >= 224 || (a == 100 && b >= 64 && b < 128) || (a == 169 && b == 254) || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168));
    url_free(&u);
    return ok;
}
void jmap_told_free(Told *t) {
    jmap_strs_free(&t->hosts);
    jmap_grant_free(&t->grant);
    free(t->email);
    free(t);
}
static void run_told(void *user) {
    Told *t = user;
    SetupState *st = t->st;
    st->step = t->step;
    memcpy(st->text, t->text, sizeof t->text);
    if (*t->url) memcpy(st->url, t->url, sizeof t->url);
    memcpy(st->host, t->ask, sizeof t->ask);
    memcpy(st->code, t->code, sizeof t->code);
    memcpy(st->visit, t->visit, sizeof t->visit);
    if (t->ways) st->ways = t->ways;
    st->needs_ok = *t->ask;
    st->ok = t->ok;
    for (int i = 0; i < t->hosts.n; i++) jmap_accept(t->email, t->hosts.v[i]); // where it has just signed in: the account stays with these
    if (t->grant.access) jmap_granted(t->email, &t->grant);
    if (t->open) open_uri(t->visit, NULL);
    st->done = t->done;
    model_changed(CH_ACCOUNTS);
    jmap_told_free(t);
}
Told *jmap_told_new(SetupState *st, int step, const char *text) {
    Told *t = xcalloc(1, sizeof *t);
    *t = (Told){.st = st, .step = step};
    snprintf(t->text, sizeof t->text, "%s", text);
    return t;
}
void jmap_told_send(Told *t) { loop_post(run_told, t); }
static void probe_step(int step, const char *text, void *user) { jmap_told_send(jmap_told_new(user, step, text)); }
static void probe(Job *j) {
    Session *s = NULL;
    char *url = NULL, *login = NULL, err[ERR_TEXT] = "", ask[256] = "";
    Net n = jmap_discover(j->http, &(Login){j->id, j->server, j->user_, j->secret, j->token, &j->hosts, ask}, probe_step, j->user, &s, &url, &login, err);
    Told *t;
    if (n == NET_OK && s) {
        // The session is there; does the mail behind it answer too?
        Req q;
        char *auth = jmap_auth_header(login, j->secret, j->token);
        probe_step(3, tr("Reading your mailboxes"), j->user);
        jmap_req_start(&q, s);
        int c = jmap_req_get(&q, CAP_MAIL, "Mailbox", NULL, 0, "[\"id\",\"name\",\"totalEmails\"]");
        n = jmap_req_send(&q, NULL, j->http, auth);
        const Json *list = json_get(jmap_req_result(&q, c, "Mailbox/get"), "list");
        i64 mails = 0;
        for (const Json *b = list ? list->child : NULL; b; b = b->next) mails += json_int(b, "totalEmails", 0);
        const bool many = n == NET_OK && str_eq(jmap_req_error(&q, c), "requestTooLarge"); // more than it gives at once (Stalwart 1): it has them, and the sync fetches them page by page
        if (many) snprintf(err, sizeof err, tr("Connected: more than %d mailboxes"), s->max_get);
        else if (n == NET_OK && !list) {
            const char *why = jmap_req_error_text(&q, c);
            n = NET_REFUSED;
            snprintf(err, sizeof err, tr("Signed in, but the server does not show the mailboxes of this account: %.150s"), CLIP(why ? why : tr("no reason given"), 150));
        } else if (n != NET_OK) snprintf(err, sizeof err, tr("Signed in, but the mail does not answer. %.600s"), CLIP(q.err, 600));
        else snprintf(err, sizeof err, tr("Connected: %d mailboxes, %lld messages"), list->len, (long long)mails);
        t = jmap_told_new(j->user, 3, err);
        snprintf(t->url, sizeof t->url, "%s", url);
        t->ok = n == NET_OK;
        if (t->ok) { t->email = xstrdup(j->id); jmap_session_hosts(s, &t->hosts); }
        wipe(auth, strlen(auth));
        free(auth);
        jmap_req_free(&q);
    } else {
        t = jmap_told_new(j->user, n == NET_AUTH ? 2 : 1, err);
        memcpy(t->ask, ask, sizeof ask);
    }
    t->done = true;
    jmap_told_send(t);
    jmap_session_drop(s);
    free(url);
    free(login);
}
// http://x.ge/a.png is asked for as https://x.ge/a.png, and if that does not work the picture stays out: in the clear everybody on
// the way would read which letter lies open here. A port that was named is for the other way of speaking, so it goes as well
static char *encrypted(const char *url) {
    Url u;
    Buf b = {0};
    if (str_istarts(url, "http://") && url_parse(url, &u)) {
        const bool v6 = strchr(u.host, ':');
        buf_fmt(&b, "https://%s%s%s%s", v6 ? "[" : "", u.host, v6 ? "]" : "", u.path);
        url_free(&u);
    } else buf_str(&b, url);
    return b.p;
}
// The list on which an issuer names the certificates that he has withdrawn (pim/smime_crl.c). Its addresses stand in a certificate, so they are as
// foreign as those in a letter. By http where it is written so: the list is signed, and nearly all of them are published in no other way
static bool list_in_time(size_t done, size_t total, void *user) { (void)done, (void)total; return now_s() < *(double *)user; }
static void list_run(Job *j) {
    bool used = false;
    for (char *u = j->id, *next; *u && !used; u = next) {
        const size_t n = strcspn(u, "\n");
        next = u + n + (u[n] != 0);
        u[n] = 0;
        if (!public_host(u) || (!str_istarts(u, "https://") && !str_istarts(u, "http://"))) continue;
        HttpRes r = {0};
        double until = now_s() + 120; // however slowly it drips
        if (http_do(j->http, &(HttpReq){.method = "GET", .url = u, .headers = (const char *const[]){"Accept: application/pkix-crl, */*;q=0.5", NULL}, .timeout = 20, .max_size = 20 << 20,
                                        .progress = list_in_time, .user = &until, .public_only = true}, &r) && r.status == 200 && r.body.n) used = j->fn.list(r.body.p, r.body.n, j->data.p, j->data.n);
        else log_msg("crl: status %d %s", r.status, r.err);
        http_res_free(&r);
    }
    if (!used) j->fn.list(NULL, 0, j->data.p, j->data.n);
}
static void web_run(Job *j) {
    HttpRes r = {0};
    if (j->type == JOB_LIST) { list_run(j); return; }
    if (j->type == JOB_PROBE) { probe(j); return; }
    if (j->type == JOB_TRIM) { jmap_cache_trim(); return; }
    if (!public_host(j->id) || (!str_istarts(j->id, "https://") && (j->type == JOB_POST || !str_istarts(j->id, "http://")))) {
        if (j->type == JOB_POST) answer_done(j, false, tr("This address cannot be used safely."));
        else answer_blob(j, NULL, tr("This address cannot be used safely."));
        return;
    }
    if (j->type == JOB_REMOTE) { // no cookies, no referrer, and never from a cache another letter could time
        char *url = encrypted(j->id);
        bool ok = http_do(j->http, &(HttpReq){.method = "GET", .url = url, .headers = (const char *const[]){"Accept: image/*", NULL}, .timeout = 20,
                                              .max_size = 20 << 20, .public_only = true}, &r); // a redirect is not followed: it is a way to be sent somewhere else
        free(url);
        char err[ERR_TEXT] = "";
        bool good = ok && r.status == 200;
        if (!good && ok) snprintf(err, sizeof err, "%s", r.status >= 300 && r.status < 400 ? tr("The picture has moved to another address. Fosta did not follow it there.") : tr("The picture is not there."));
        answer_blob(j, good ? &r.body : NULL, good ? NULL : ok ? err : r.err);
    } else { // RFC 8058: no redirects, no credentials
        const char *body = j->name ? j->name : "";
        bool ok = http_do(j->http, &(HttpReq){.method = "POST", .url = j->id, .headers = (const char *const[]){"Content-Type: application/x-www-form-urlencoded", NULL},
                                              .body = body, .body_n = strlen(body), .timeout = 20, .max_size = 1 << 20, .public_only = true}, &r);
        char err[ERR_TEXT] = "";
        if (ok) snprintf(err, sizeof err, "%s", tr("The sender's server did not accept it."));
        ok = ok && r.status >= 200 && r.status < 300;
        answer_done(j, ok, ok ? NULL : *r.err ? r.err : err);
    }
    http_res_free(&r);
}
static void *web_main(void *user) {
    int me = (int)(intptr_t)user;
    pthread_mutex_lock(&web.mu);
    while (!web.stop) {
        if (!web.jobs.n) { web.idle++; pthread_cond_wait(&web.cv, &web.mu); web.idle--; continue; }
        Job *j = web.jobs.v[0];
        vec_del(&web.jobs, 0);
        pthread_mutex_unlock(&web.mu);
        j->http = web.client[me];
        web_run(j);
        job_free(j);
        pthread_mutex_lock(&web.mu);
    }
    web.ended++;
    pthread_mutex_unlock(&web.mu);
    return NULL;
}
static void web_add(Job *j) {
    pthread_mutex_lock(&web.mu);
    vec_push(&web.jobs, j);
    if (web.jobs.n > web.idle && web.threads < COUNT(web.thread)) { // not only when none is idle: one that was called a moment ago still counts as idle, and two jobs would stand behind each other
        web.client[web.threads] = http_new();
        if (!pthread_create(&web.thread[web.threads], NULL, web_main, (void *)(intptr_t)web.threads)) web.threads++;
        else http_free(web.client[web.threads]);
    }
    pthread_cond_signal(&web.cv);
    pthread_mutex_unlock(&web.mu);
}
void jmap_web_remote(const char *url, BlobFn fn, void *user) {
    Job *j = job_new(JOB_REMOTE, url, NULL, NULL);
    j->fn.blob = fn;
    j->user = user;
    web_add(j);
}
void jmap_web_list(const char *urls, const void *about, size_t n, ListFn fn) {
    Job *j = job_new(JOB_LIST, urls, NULL, NULL);
    buf_add(&j->data, about, n);
    j->fn.list = fn;
    web_add(j);
}
void jmap_web_post(const char *url, const char *body, void (*fn)(bool, const char *, void *), void *user) {
    Job *j = job_new(JOB_POST, url, body, NULL);
    j->fn.done = fn;
    j->user = user;
    web_add(j);
}
void jmap_web_probe(const char *email, const char *server, const char *user, const char *secret, bool token, const Strs *hosts, SetupState *st) {
    Job *j = job_new(JOB_PROBE, email, NULL, NULL);
    j->server = xstrdup(server);
    j->user_ = xstrdup(user);
    j->secret = xstrdup(secret);
    j->token = token;
    for (int i = 0; i < hosts->n; i++) jmap_strs_add(&j->hosts, hosts->v[i]);
    j->user = st;
    *st = (SetupState){0};
    snprintf(st->text, sizeof st->text, "%s", tr("Looking for your mail server"));
    web_add(j);
}
void jmap_web_trim(void) { web_add(job_new(JOB_TRIM, NULL, NULL, NULL)); }
void jmap_web_stop(void) {
    pthread_mutex_lock(&web.mu);
    web.stop = true;
    while (web.ended < web.threads) {
        for (int i = 0; i < web.threads; i++) http_abort(web.client[i]);
        pthread_cond_broadcast(&web.cv);
        pthread_mutex_unlock(&web.mu);
        nanosleep(&(struct timespec){0, 5000000}, NULL);
        pthread_mutex_lock(&web.mu);
    }
    int n = web.threads;
    pthread_mutex_unlock(&web.mu);
    for (int i = 0; i < n; i++) { pthread_join(web.thread[i], NULL); http_free(web.client[i]); }
    for (int i = 0; i < web.jobs.n; i++) job_free(web.jobs.v[i]);
    vec_free(&web.jobs);
    web.threads = web.idle = web.ended = 0;
    web.stop = false;
}

// ── Push: an EventSource (RFC 8620, 7.3) ────────────────────────
typedef struct { Acc *a; const char *account[CAP_COUNT]; Buf line, event, data; double opened; int types; } Stream;
static void changed(Stream *s, const Json *j) { // a StateChange
    const Json *all = json_get(j, "changed");
    for (const Json *x = all && all->type == J_OBJ ? all->child : NULL; x; x = x->next) { // of an account that is shared with us?
        bool ours = false;
        for (int i = 0; i < CAP_COUNT; i++) ours |= str_eq(s->account[i], x->key);
        if (ours || x->type != J_OBJ) continue;
        Post *p = jmap_post_new(s->a, jmap_run_pushed);
        Buf b = {0};
        json_write(x, &b);
        p->a = keep(p, x->key);
        p->json = json_parse(&p->arena, b.p, b.n);
        buf_free(&b);
        jmap_post_send(p);
    }
    pthread_mutex_lock(&s->a->mu);
    for (int t = 0; t < T_COUNT; t++) {
        const char *acc = s->account[JMAP_TYPES[t].cap], *st = acc ? json_str(json_get(all, acc), JMAP_TYPES[t].name) : NULL;
        if (!st && acc && t == T_CONTACT) st = json_str(json_get(all, acc), "Contact"); // as Cyrus calls it here
        if (!st) continue;
        free(s->a->pushed[t]);
        s->a->pushed[t] = xstrdup(st);
    }
    pthread_cond_signal(&s->a->wake);
    pthread_mutex_unlock(&s->a->mu);
}
static void stream_line(Stream *s) {
    char *l = s->line.p ? s->line.p : "";
    if (!*l) { // the event is complete
        if (s->data.n && (!s->event.n || str_eq(s->event.p, "state"))) {
            Arena arena = {0};
            changed(s, json_parse(&arena, s->data.p, s->data.n));
            arena_free(&arena);
        }
        s->event.n = s->data.n = 0;
        if (s->event.p) *s->event.p = 0;
        return;
    }
    size_t n = strcspn(l, ":");
    const char *v = l[n] ? l + n + 1 + (l[n + 1] == ' ') : "";
    if (n == 5 && !strncmp(l, "event", 5)) { s->event.n = 0; buf_str(&s->event, v); }
    else if (n == 4 && !strncmp(l, "data", 4)) { if (s->data.n) buf_ch(&s->data, '\n'); buf_str(&s->data, v); }
}
static bool stream_data(const void *p, size_t n, void *user) {
    Stream *s = user;
    if (!n) { // the server listens to us: what changed while it did not is asked for now, its first word may take half a minute
        pthread_mutex_lock(&s->a->mu);
        s->a->sync_now = true;
        pthread_cond_signal(&s->a->wake);
        pthread_mutex_unlock(&s->a->mu);
        return !atomic_load(&s->a->stop);
    }
    if (!s->opened) {
        s->opened = now_s();
        pthread_mutex_lock(&s->a->mu);
        s->a->push_up = true;
        s->a->sync_now = true; // for what changed while nobody listened
        pthread_cond_signal(&s->a->wake);
        pthread_mutex_unlock(&s->a->mu);
    }
    for (const char *c = p; n--; c++) {
        if (*c == '\r') continue;
        if (*c != '\n') { buf_ch(&s->line, *c); continue; }
        stream_line(s);
        s->line.n = 0;
        if (s->line.p) *s->line.p = 0;
    }
    return !atomic_load(&s->a->stop) && s->line.n < 1 << 20 && s->data.n < 1 << 20;
}
double jmap_backoff(int failures, double most) { // 1, 2, 4 ... seconds, each somewhere between half and one and a half: not all at once after an outage
    u32 r;
    random_bytes(&r, sizeof r);
    return MIN(ldexp(1, MIN(failures, 12)), most) * (0.5 + (double)r / 4294967296.0);
}
void *jmap_push_main(void *user) {
    Acc *a = user;
    HttpClient *h = http_new();
    jmap_acc_client(a, h, true);
    int failures = 0;
    while (!atomic_load(&a->stop)) {
        Session *ses = jmap_acc_session(a);
        double pause = 0;
        bool lost = false;
        if (ses && ses->events) {
            Stream s = {.a = a};
            Buf url = {0};
            for (int i = 0; i < CAP_COUNT; i++) s.account[i] = ses->account[i];
            expand(&url, ses->events, (const char *const[]){"types", "*", "closeafter", "no", "ping", "30", NULL});
            HttpRes r;
            // The pings tell a quiet line from a dead one
            http_do(h, &(HttpReq){.method = "GET", .url = url.p, .headers = (const char *const[]){ses->auth, "Accept: text/event-stream", "Cache-Control: no-cache", NULL},
                                  .timeout = 95, .on_data = stream_data, .user = &s}, &r);
            log_msg("push: ended, status %d %s", r.status, r.err);
            failures = s.opened && now_s() - s.opened > 60 ? 0 : failures + 1;
            lost = s.opened || !r.status; // the line broke, or nobody is there: let the worker see whether we are still online
            http_res_free(&r);
            buf_free(&url);
            buf_free(&s.line); buf_free(&s.event); buf_free(&s.data);
            pause = jmap_backoff(failures, 300);
        }
        pthread_mutex_lock(&a->mu);
        a->push_up = false;
        if (pause > 0) { a->sync_now |= lost; pthread_cond_signal(&a->wake); } // without a stream it polls
        struct timespec until;
        clock_gettime(CLOCK_MONOTONIC, &until);
        until.tv_sec += (time_t)pause;
        until.tv_nsec += (long)((pause - floor(pause)) * 1e9);
        if (until.tv_nsec >= 1000000000) { until.tv_nsec -= 1000000000; until.tv_sec++; }
        a->waiting = true;
        int e = 0;
        if (pause > 0) while (!atomic_load(&a->stop) && a->waiting && !a->push_soon && !e) e = pthread_cond_timedwait(&a->slot, &a->mu, &until);
        if (a->push_soon) failures = 0;
        a->push_soon = false;
        // Without a connection: until the worker has one
        while (!atomic_load(&a->stop) && !(a->ses && a->ses->events)) pthread_cond_wait(&a->slot, &a->mu);
        pthread_mutex_unlock(&a->mu);
        jmap_session_drop(ses);
    }
    jmap_acc_client(a, h, false);
    http_free(h);
    pthread_mutex_lock(&a->mu);
    a->push_done = true;
    pthread_mutex_unlock(&a->mu);
    return NULL;
}
