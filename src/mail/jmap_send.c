// Letters: drafts, sending, taking back, and those the server holds until later.
// Nothing here may ever send a letter twice: before one leaves, "tried" is on
// the disk, and after a broken connection the server is asked what it has.
#include "mail/draft_json.h"
#include "mail/jmap_ops.h"
#include "mail/parts.h"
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
static const Json *identity_get(Acc *a, Arena *arena, const char *want) { // that one, or the one with the account's address, or any
    const Json *any = NULL, *own = NULL;
    if (want && *want && *want != '#' && jmap_set_has(&a->known[T_IDENTITY], want)) return jmap_stored(a, arena, T_IDENTITY, want);
    const Set *k = &a->known[T_IDENTITY];
    for (u32 i = 0; i < k->cap && !own; i++) {
        const Json *j = jmap_set_at(k, i) ? jmap_stored(a, arena, T_IDENTITY, jmap_set_at(k, i)) : NULL;
        if (!j) continue;
        if (!any) any = j;
        if (str_ieq(json_str(j, "email"), a->email)) own = j;
    }
    return own ? own : any;
}
static Net identity_need(Acc *a, Arena *arena, const char *want, const Json **out, char why[ERR_TEXT]) {
    if ((*out = identity_get(a, arena, want))) return NET_OK;
    if (!a->ses->account[CAP_SUBMIT]) { snprintf(why, ERR_TEXT, "%s", tr("This server only lets you read mail, not send it.")); return NET_REFUSED; }
    // None is there: some servers wait for the first program to make one
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_SUBMIT, "Identity/set"), g;
    jw_key(&q.w, "create"); jw_obj(&q.w); jw_key(&q.w, "i"); jw_obj(&q.w);
    jw_kstr(&q.w, "name", ""); jw_kstr(&q.w, "email", a->email);
    jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    g = jmap_req_get(&q, CAP_SUBMIT, "Identity", NULL, 0, NULL);
    Net n = jmap_call(a, &q);
    const Json *list = json_get(jmap_req_result(&q, g, "Identity/get"), "list");
    for (const Json *j = list ? list->child : NULL; j; j = j->next) jmap_object_take(a, T_IDENTITY, j);
    if (n == NET_OK && !(*out = identity_get(a, arena, want))) {
        n = NET_REFUSED;
        jmap_set_error_text(json_path(jmap_req_result(&q, c, "Identity/set"), "notCreated/i"), why);
    } else if (n != NET_OK) snprintf(why, ERR_TEXT, "%s", q.err);
    a->want |= 1u << T_IDENTITY;
    jmap_req_free(&q);
    return n;
}

// ── What is written ─────────────────────────────────────────────
typedef struct { Acc *a; Rec *r; } Going;
static bool still_goes(size_t done, size_t total, void *user) { // a draft that is taken back while its files go up
    Going *g = user;
    (void)done; (void)total;
    return !atomic_load(&g->a->stop) && !jmap_withdrawn(g->a, g->r);
}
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
static Net file_up(Acc *a, Rec *r, int i, char why[ERR_TEXT]) { // makes sure files.v[i] has a blob
    OutFile *f = &r->op->draft->files.v[i];
    char key[80];
    if (to_be_finished(r)) { log_msg("a file of a letter that is to be signed or encrypted stays here"); may_go(r, why); return NET_REFUSED; } // it is inside the finished one
    if ((f->blob && *f->blob != '#') || f->progress < 0) return NET_OK;
    Buf b = {0};
    char *there = f->blob ? jmap_ref_find(a, f->blob) : NULL; // the draft it comes from has brought it there meanwhile
    if (there) { free(f->blob); f->blob = there; return NET_OK; }
    jmap_kept_name(a, r, i, key);
    const void *p = f->data.p;
    size_t n = f->data.n;
    if (!n && jmap_kept_get(key, &b)) p = b.p, n = b.n;
    if (!n && f->path && read_file(f->path, &b)) p = b.p, n = b.n;
    if (!n && f->size && left_out(r, f)) { buf_free(&b); return NET_OK; }
    if (!n && f->size) { snprintf(why, ERR_TEXT, tr("The attachment %.120s is no longer there. Attach it again."), CLIP(text_or(f->name, ""), 120)); buf_free(&b); return NET_REFUSED; }
    char err[ERR_TEXT] = "";
    Net res = jmap_upload_file(a, a->http, p, n, f->type, still_goes, &(Going){a, r}, &there, err);
    r->full = res != NET_OK && jmap_over_quota;
    if (there) {
        a->onward = true;
        if (p && p == f->data.p) { // it came out of the cache, where it lies under the name that the server has forgotten: after the next start this one is asked for
            char at[300];
            snprintf(at, sizeof at, "%d/%.120s/blob/%.140s", a->id, a->email, there);
            jmap_cache_put(at, p, n);
        }
        free(f->blob);
        f->blob = there;
        char ref[100];
        snprintf(ref, sizeof ref, KEPT_BLOB "%s", key);
        if (r->late) jmap_ref_set(a, ref, there); // the interface knows it under this name
    }
    if (res != NET_OK) snprintf(why, ERR_TEXT, "%.80s%s%.600s", CLIP(text_or(f->name, tr("Attachment")), 80), ": ", CLIP(err, 600));
    buf_free(&b);
    return res;
}
// The name that file i has in this version of the letter (an Email with FILE_PROPS); NULL: it is not in it
static const char FILE_PROPS[] = "[\"id\",\"attachments\",\"htmlBody\"]";
static bool is_file(const Json *p) { return json_str(p, "blobId") && (json_str(p, "name") || !str_istarts(text_or(json_str(p, "type"), ""), "text/")); }
static const char *blob_now(const Json *e, const Draft *d, int i) {
    const OutFile *f = &d->files.v[i];
    const Json *lists[] = {json_get(e, "attachments"), json_get(e, "htmlBody")};
    enum { BOTH, SIZE, NAME, WAYS }; // a server may write a name in another way, or count otherwise: then it has to be the only one
    for (int way = BOTH; way < WAYS; way++) {
        const char *found = NULL;
        int n = 0, before = 0; // two of the same name and size keep their order
        for (int k = 0; k < i; k++) before += d->files.v[k].size == f->size && str_eq(d->files.v[k].name, f->name);
        for (int l = 0; l < COUNT(lists); l++)
            for (const Json *p = lists[l] && lists[l]->type == J_ARR ? lists[l]->child : NULL; p; p = p->next) {
                if (!is_file(p)) continue;
                bool size = (u64)json_int(p, "size", 0) == f->size, name = false;
                { char *theirs = str_line(xstrdup(text_or(json_str(p, "name"), ""))); name = str_eq(theirs, text_or(f->name, "")); free(theirs); }
                if (way == BOTH ? !size || !name : way == SIZE ? !size : !name) continue;
                if (n++ == (way == BOTH ? before : 0)) found = json_str(p, "blobId");
            }
        if (found && (way == BOTH || n == 1)) return found;
    }
    return NULL;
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
    Req q;
    jmap_req_start(&q, a->ses);
    int c = ids.n ? jmap_req_get(&q, CAP_MAIL, "Email", (const char *const *)ids.v, MIN(ids.n, a->ses->max_get), FILE_PROPS) : 0;
    if (ids.n) n = jmap_call(a, &q);
    const Json *list = ids.n && n == NET_OK ? json_get(jmap_req_result(&q, c, "Email/get"), "list") : NULL;
    if (ids.n && n == NET_OK && !list) n = NET_LATER;
    for (int i = 0; i < d->files.n; i++)
        for (const Json *e = list ? list->child : NULL; e && d->files.v[i].blob; e = e->next) {
            const char *now = blob_now(e, d, i);
            if (!now || str_eq(now, d->files.v[i].blob)) continue;
            char *is = xstrdup(now);
            free(d->files.v[i].blob);
            d->files.v[i].blob = is;
            *any = true;
            break;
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
// One that still lies where it was taken from, as long as it was then, goes up once more
static bool files_there(Rec *r, const Json *bad, bool found) {
    Draft *d = r->op->draft;
    bool named = false, any = false;
    struct stat st;
    for (int i = 0; i < d->files.n; i++) named |= d->files.v[i].blob && blamed(bad, d->files.v[i].blob);
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        if (!f->blob || !f->path || (named ? !blamed(bad, f->blob) : found) || stat(f->path, &st) || !S_ISREG(st.st_mode) || (u64)st.st_size != f->size || access(f->path, R_OK)) continue;
        free(f->blob);
        f->blob = NULL;
        any = true;
    }
    return any;
}
// The server has forgotten blobs: from our own copies, else by the name they have now. What is nowhere is left out of a
// draft; a letter does not go out without it
static bool files_again(Acc *a, Rec *r, const Json *bad, int pass, Net *known, char why[ERR_TEXT]) { // known: not NET_OK: it could not be found out, so all of it is tried again later
    jmap_uploads_forget(a);
    if (!pass) {
        bool here = files_here(a, r), there = false;
        *known = files_of_versions(a, r, &there);
        if (*known != NET_OK && *known != NET_REFUSED) return false;
        *known = NET_OK;
        if (files_there(r, bad, here || there) || here || there) return true;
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
        snprintf(key, sizeof key, "%d/%.120s/blob/%.140s", a->id, a->email, f->blob);
        if (!f->data.n && !jmap_cache_get(key, &b)) {
            jmap_kept_name(a, r, i, key);
            if (!jmap_kept_get(key, &b)) { buf_free(&b); continue; }
        }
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
    char ref[300];
    if (!f->cid || !*f->cid || d->plain || !d->html) return false;
    snprintf(ref, sizeof ref, "cid:%.290s", f->cid);
    return strstr(d->html, ref) != NULL;
}
static void file_part(JW *w, const OutFile *f, bool inside) {
    jw_obj(w);
    jw_kstr(w, "blobId", f->blob);
    jw_kstr(w, "type", text_or(f->type, "application/octet-stream"));
    if (f->name && *f->name) jw_kstr(w, "name", f->name);
    jw_kstr(w, "disposition", inside ? "inline" : "attachment");
    if (f->cid && *f->cid) jw_kstr(w, "cid", f->cid);
    jw_end_obj(w);
}
static void body(JW *w, const Draft *d) { // mixed(alternative(text, related(html, pictures)), files)
    int inside = 0, files = 0;
    for (int i = 0; i < d->files.n; i++) if (!d->files.v[i].blob) continue; else if (in_text(d, &d->files.v[i])) inside++; else files++;
    bool html = !d->plain && d->html && *d->html;
    Buf plain = {0};
    if (d->text && *d->text) buf_str(&plain, d->text); else if (html) jmap_signature_text(d->html, &plain);
    jw_key(w, "bodyValues");
    jw_obj(w);
    jw_key(w, "t"); jw_obj(w); jw_kstr(w, "value", plain.p ? plain.p : ""); jw_end_obj(w);
    if (html) { jw_key(w, "h"); jw_obj(w); jw_kstr(w, "value", d->html); jw_end_obj(w); }
    jw_end_obj(w);
    buf_free(&plain);
    jw_key(w, "bodyStructure");
    if (files) open_multi(w, "multipart/mixed");
    if (html) open_multi(w, "multipart/alternative");
    part(w, "t", "text/plain");
    if (inside) open_multi(w, "multipart/related");
    if (html) part(w, "h", "text/html");
    for (int i = 0; i < d->files.n; i++) if (d->files.v[i].blob && in_text(d, &d->files.v[i])) file_part(w, &d->files.v[i], true);
    if (inside) close_multi(w);
    if (html) close_multi(w);
    for (int i = 0; i < d->files.n; i++) if (d->files.v[i].blob && !in_text(d, &d->files.v[i])) file_part(w, &d->files.v[i], false);
    if (files) close_multi(w);
}
static void addresses(JW *w, const char *key, const Addrs *a) { if (a->n) jmap_addrs_write(w, key, a); }
static const char TRIED[] = "$fosta-tried"; // on the server, a letter whose sending began when the disk could not take a note of it
static void went_at(JW *w, const Rec *r) { // its place among the others in Sent
    char at[40];
    time_t t = r->send_at ? (time_t)r->send_at : time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(at, sizeof at, "%Y-%m-%dT%H:%M:%SZ", &tm);
    jw_kstr(w, "receivedAt", at);
}
static void letter(JW *w, const Rec *r, const Json *me, const char *box) { // an Email to create; for put_letter only
    const Draft *d = r->op->draft;
    bool filed = r->op->type == OP_FILED;
    jw_obj(w);
    if (to_be_finished(r)) { jw_end_obj(w); return; } // put_letter does not let it come so far
    jw_key(w, "mailboxIds"); jw_obj(w); jw_kbool(w, box, true); jw_end_obj(w);
    jw_key(w, "keywords"); jw_obj(w); jw_kbool(w, "$seen", true); if (!filed) jw_kbool(w, "$draft", true); jw_end_obj(w);
    if (filed) went_at(w, r);
    jw_key(w, "from"); jw_arr(w); jw_obj(w);
    jw_kstr(w, "name", text_or(json_str(me, "name"), NULL)); jw_kstr(w, "email", json_str(me, "email"));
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
    body(w, d);
    jw_end_obj(w);
}
static Net original(Acc *a, Rec *r, char why[ERR_TEXT]) { // forwarded whole, as an attachment
    Draft *d = r->op->draft;
    for (int i = 0; i < d->files.n; i++) if (str_ieq(d->files.v[i].type, "message/rfc822")) return NET_OK;
    if (!d->as_attachment || (!r->forwards && r->op->type == OP_DRAFT)) return NET_OK;
    if (!r->forwards) { snprintf(why, ERR_TEXT, "%s", tr("The letter you are forwarding lies in another account. Save it as a file and attach that.")); return NET_REFUSED; }
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){r->forwards}, 1, "[\"blobId\",\"subject\",\"size\"]");
    Net n = jmap_call(a, &q);
    const Json *e = json_path(jmap_req_result(&q, c, "Email/get"), "list/0");
    if (n == NET_OK && json_str(e, "blobId")) {
        Buf name = {0};
        buf_fmt(&name, "%.100s.eml", text_or(json_str(e, "subject"), "message"));
        str_line(name.p);
        for (char *s = name.p; *s; s++) if (*s == '/') *s = ' ';
        vec_push(&d->files, ((OutFile){.name = name.p, .type = xstrdup("message/rfc822"), .blob = xstrdup(json_str(e, "blobId")), .size = (u64)json_int(e, "size", 0)}));
    } else if (n == NET_OK) { n = NET_REFUSED; snprintf(why, ERR_TEXT, "%s", tr("The letter you are forwarding is no longer on the server.")); }
    jmap_req_free(&q);
    return n;
}
// All versions of a draft that this line of it (see draft_json.h) has brought to the server up to `before`, by the mark in their Message-IDs. The one of that
// very moment is an earlier try of the same op, and the note of it was not on the disk when the power went (547). It needs no
// memory of ours, and so finds those too that came there just before a crash
static Net find_marked(Acc *a, const char *mark, u64 before, Strs *out, Strs *others, bool *here_too, bool *newer) { // others: those of the same letter that were never read into this one; here_too: some of them written on this computer. newer: some are from after `before`, and the power has taken the op that made them
    enum { PAGE = 200, MOST = 50 };
    Net n = NET_OK;
    int at = 0;
    for (int page = 0, more = 1; n == NET_OK && more && page < MOST; page++) {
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
        const Json *list = json_get(jmap_req_result(&q, g, "Email/get"), "list"), *ids = json_get(jmap_req_result(&q, c, "Email/query"), "ids");
        if (n == NET_OK && (!list || !ids)) n = NET_LATER; // not knowing is not "nothing there"
        for (const Json *e = list ? list->child : NULL; e; e = e->next) {
            const Json *id = json_at(json_get(e, "messageId"), 0);
            u64 when;
            bool here;
            if (id && id->type == J_STR && json_str(e, "id") && mark_of(id->str, mark, &when)) { if (when <= before) jmap_strs_add(out, json_str(e, "id")); else if (newer) *newer = true; }
            else if (others && id && id->type == J_STR && json_str(e, "id") && mark_other(id->str, mark, &here)) jmap_strs_add(others, json_str(e, "id")), *here_too |= here;
        }
        const Json *said = jmap_req_result(&q, c, "Email/query");
        at += ids ? (int)ids->len : 0;
        more = ids && ids->len && (json_get(said, "total") ? at < json_int(said, "total", 0) : (i64)ids->len >= MIN(json_int(said, "limit", PAGE), MIN(PAGE, a->ses->max_get)));
        jmap_req_free(&q);
    }
    return n;
}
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
        if (seen != NET_OK) return seen;
        if (!newer) jmap_set_add(&a->looked, mark); // else whoever comes next has to look again: to that one they are older
    }
    return NET_OK;
}
// Everything a letter needs before it can be created
static Net make_ready(Acc *a, Rec *r, Arena *arena, const Json **me, char why[ERR_TEXT]) {
    if (r->part) return identity_need(a, arena, r->op->draft->identity, me, why); // the rest was done for the first
    jmap_refs_in(a, r);
    r->full = false;
    Net seen = versions_find(a, r);
    if (seen != NET_OK) return seen;
    Net n = identity_need(a, arena, r->op->draft->identity, me, why);
    if (n == NET_OK) n = original(a, r, why);
    if (r->op->type != OP_DRAFT && (r->op->json || to_be_finished(r))) return n; // its files are inside
    for (int i = 0; n == NET_OK && i < r->op->draft->files.n && !jmap_withdrawn(a, r); i++) n = file_up(a, r, i, why);
    return n;
}
// Has an earlier try got through? Looks for our Message-ID among the newest letters of the boxes it can be in
static Net find_letter(Acc *a, Rec *r, bool *still_draft) {
    static const Role WHERE[] = {ROLE_SENT, ROLE_SCHEDULED, ROLE_DRAFTS}; // one that went out says more than one that came late among the drafts (516)
    jmap_litter_adopt(a); // what an earlier run was to delete is not taken for the letter: it goes any moment (539)
    char bare[300];
    const char *id = r->message_id + (*r->message_id == '<');
    snprintf(bare, sizeof bare, "%.*s", (int)strcspn(id, ">"), id);
    Req q;
    jmap_req_start(&q, a->ses);
    int calls[COUNT(WHERE)];
    for (int i = 0; i < COUNT(WHERE); i++) {
        const Box *b = jmap_box_by_role(a, WHERE[i]);
        calls[i] = -1;
        if (!b) continue;
        int c = jmap_req_open(&q, CAP_MAIL, "Email/query");
        jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "inMailbox", b->jid); jw_end_obj(&q.w);
        jw_key(&q.w, "sort"); jw_raw(&q.w, "[{\"property\":\"receivedAt\",\"isAscending\":false}]");
        jw_kint(&q.w, "limit", 50);
        jmap_req_close(&q);
        calls[i] = jmap_req_open(&q, CAP_MAIL, "Email/get");
        jmap_req_ref(&q, "#ids", c, "Email/query", "/ids");
        jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"messageId\",\"keywords\"]");
        jmap_req_close(&q);
    }
    Net n = q.n ? jmap_call(a, &q) : NET_OK;
    for (int i = 0; n == NET_OK && i < COUNT(WHERE); i++) {
        const Json *list = calls[i] < 0 ? NULL : json_get(jmap_req_result(&q, calls[i], "Email/get"), "list");
        if (calls[i] >= 0 && !list) n = NET_LATER; // not knowing is no reason to send again
        for (const Json *e = list ? list->child : NULL; e; e = e->next) {
            const Json *m = json_at(json_get(e, "messageId"), 0);
            const char *jid = json_str(e, "id");
            if (!m || m->type != J_STR || !str_eq(m->str, bare) || !jid || part_of(json_get(e, "keywords")) != r->part || jmap_strs_has(&a->litter, jid)) continue;
            const bool draft = json_bool(json_get(e, "keywords"), "$draft", false);
            if (r->email_jid) { if (draft && !str_eq(r->email_jid, jid)) jmap_litter_add(a, jid); continue; } // the same once more: an answer had been lost
            r->email_jid = xstrdup(jid);
            *still_draft = draft;
            r->tried |= json_bool(json_get(e, "keywords"), TRIED, false);
        }
    }
    jmap_req_free(&q);
    return n;
}
// What became of an order to delete letters. Those that the server only could not delete just now are kept in mind (jmap_litter_add):
// what is asked for has been done, and nobody waits for this. True: the server has taken a look at it
static bool deleted(Acc *a, const Req *q, int c, const char *const *ids, int n) {
    const Json *res = jmap_req_result(q, c, "Email/set"), *bad = json_get(res, "notDestroyed");
    const char *whole = res ? NULL : jmap_req_error(q, c);
    if (!res && whole && !jmap_is_passing(whole)) return false; // refused for good
    for (int i = 0; i < n; i++) {
        const char *why = res ? json_str(json_get(bad, ids[i]), "type") : "serverFail";
        if (*ids[i] != '#' && why && jmap_is_passing(why)) jmap_litter_add(a, ids[i]);
    }
    return res != NULL;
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
                if (e && (json_bool(words, "$draft", false) || part_of(words))) jmap_strs_add(&now, all[i]);
                else if (!e && !(seen && jmap_said_gone(res, all[i]))) jmap_strs_add(&open_, all[i]); // not seen, not deleted
            }
            jmap_req_free(&q);
            if (n == NET_OK && now.n) {
                jmap_req_start(&q, a->ses);
                c = jmap_req_open(&q, CAP_MAIL, "Email/set");
                jw_kstr(&q.w, "ifInState", state);
                jw_key(&q.w, "destroy"); jw_arr(&q.w);
                for (int i = 0; i < now.n; i++) jw_str(&q.w, now.v[i]);
                jw_end_arr(&q.w);
                jmap_req_close(&q);
                n = jmap_call(a, &q);
                res = n == NET_OK ? jmap_req_result(&q, c, "Email/set") : NULL;
                const Json *bad = json_get(res, "notDestroyed");
                const char *whole = n == NET_OK && !res ? text_or(jmap_req_error(&q, c), "serverFail") : NULL;
                again = !last && str_eq(whole, "stateMismatch");
                for (int i = 0; n == NET_OK && !again && i < now.n; i++) {
                    const char *why = res ? json_str(json_get(bad, now.v[i]), "type") : whole;
                    if (why && jmap_is_passing(why)) jmap_strs_add(&open_, now.v[i]);
                    else if (why && !str_eq(why, "notFound")) jmap_strs_add(refused, now.v[i]);
                }
                jmap_req_free(&q);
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
    Strs now = {0}, later = {0}, refused = {0};
    for (int i = 0; i < a->litter.n && now.n < MOST; i++) jmap_strs_add(&now, a->litter.v[i]);
    Net n = drafts_destroy(a, &now, &later, &refused);
    int over = 0;
    for (int i = 0; n == NET_OK && i < now.n; i++) if (!jmap_strs_has(&later, now.v[i])) jmap_litter_gone(a, now.v[i]), over++; // gone, no draft any more, or it may not be deleted: nobody asks again
    jmap_strs_free(&now); jmap_strs_free(&later); jmap_strs_free(&refused);
    if (over) log_msg("send: %d letters of ours that were left over are dealt with", over), jmap_db_commit(jmap_ops_db(), false);
    a->litter_tries = over ? 0 : a->litter_tries + 1;
    a->litter_at = now_s() + (over ? 0 : MIN(5 << MIN(a->litter_tries - 1, 6), 300));
    return n == NET_REFUSED ? NET_OK : n;
}
static Net drop_copies(Acc *a, Rec *r) { // the older versions. What the server cannot do just now stays, and is tried again (jmap_litter_tidy)
    Strs old = {0}, later = {0}, refused = {0};
    for (int i = 0; i < r->replaces.n; i++) if (!str_eq(r->replaces.v[i], r->email_jid) && *r->replaces.v[i] != '#' && !jmap_strs_has(&old, r->replaces.v[i])) jmap_strs_add(&old, r->replaces.v[i]);
    Net n = old.n ? drafts_destroy(a, &old, &later, &refused) : NET_OK;
    if (n == NET_OK) {
        for (int i = 0; i < later.n; i++) jmap_litter_add(a, later.v[i]);
        r->tidied |= old.n > 0;
    }
    jmap_strs_free(&old); jmap_strs_free(&later); jmap_strs_free(&refused);
    return n;
}
// The version that has just been made knows the files under names of its own, and the one before it goes, with the names the
// open letter still says. So the letter is told the new ones, and what waits for the same draft
static void files_named(Acc *a, const Rec *r, const char *jid) {
    const Draft *d = r->op->draft;
    int n = 0;
    for (int i = 0; i < d->files.n; i++) n += d->files.v[i].blob != NULL;
    if (!n) return;
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", &jid, 1, FILE_PROPS);
    const Json *e = jmap_call(a, &q) == NET_OK ? json_path(jmap_req_result(&q, c, "Email/get"), "list/0") : NULL;
    Post *p = jmap_post_new(a, jmap_run_draft_files);
    p->num = r->op->temp;
    p->ids = arena_alloc(&p->arena, (size_t)n * 2 * sizeof *p->ids);
    for (int i = 0; e && i < d->files.n; i++) {
        const char *was = d->files.v[i].blob, *is = was ? blob_now(e, d, i) : NULL;
        if (!is || str_eq(was, is)) continue;
        bool dies = false; // a version that waits is without the file: this name goes with this version, and one that has it again after that has it from a new upload (558)
        for (int k = 0; k < a->ops.n && !dies; k++) {
            Rec *next = a->ops.v[k];
            if (next == r || next->key < r->key || !next->op->draft || !((r->draft_id && next->draft_id == r->draft_id) || (d->mark && str_eq(next->op->draft->mark, d->mark)))) continue;
            dies = true;
            for (int x = 0; x < next->op->draft->files.n; x++) {
                OutFile *f = &next->op->draft->files.v[x];
                if (!str_eq(f->blob, was)) continue;
                free(f->blob);
                f->blob = xstrdup(is);
                dies = false;
            }
        } // saved together with "replaces", below
        pthread_mutex_lock(&a->mu); // and those that have only just come
        for (int k = 0; k < a->incoming.n && !dies; k++) {
            const Draft *next = a->incoming.v[k]->op->draft;
            if (!next || !d->mark || !str_eq(next->mark, d->mark)) continue;
            dies = true;
            for (int x = 0; x < next->files.n; x++) dies &= !str_eq(next->files.v[x].blob, was);
        }
        pthread_mutex_unlock(&a->mu);
        if (dies) continue;
        p->ids[p->n++] = arena_strndup(&p->arena, was, strlen(was));
        p->ids[p->n++] = arena_strndup(&p->arena, is, strlen(is));
    }
    jmap_req_free(&q);
    jmap_post_send(p);
}
// Before a letter is taken off the server that the person goes on with: its files are brought here. False: not all of them
static bool files_home(Acc *a, const char *const *jids, int n) {
    Req q;
    bool all = true;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", jids, MIN(n, a->ses->max_get), FILE_PROPS);
    const Json *list = jmap_call(a, &q) == NET_OK ? json_get(jmap_req_result(&q, c, "Email/get"), "list") : NULL;
    for (const Json *e = list ? list->child : NULL; e; e = e->next) {
        const Json *lists[] = {json_get(e, "attachments"), json_get(e, "htmlBody")};
        for (int l = 0; l < COUNT(lists); l++)
            for (const Json *p = lists[l] && lists[l]->type == J_ARR ? lists[l]->child : NULL; p; p = p->next) {
                char key[300], err[ERR_TEXT];
                Buf b = {0};
                if (!is_file(p)) continue;
                snprintf(key, sizeof key, "%d/%.120s/blob/%.140s", a->id, a->email, json_str(p, "blobId"));
                if (jmap_cache_has(key)) continue;
                all &= jmap_download(a, a->http, json_str(p, "blobId"), json_str(p, "name"), json_str(p, "type"), &b, err) && jmap_cache_has(key); // too large for the cache
                buf_free(&b);
            }
    }
    jmap_req_free(&q);
    return list && all;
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

// The one way on which a letter gets to the server, as a draft, to be sent, or into Sent: its id goes into r->email_jid
static Net put_letter(Acc *a, Rec *r, const Json *me, const char *box, char why[ERR_TEXT], bool *passing, bool *limited) {
    const OpType t = r->op->type;
    Piece one = {0};
    const char *raw = part_now(r, &one) ? one.msg : NULL, *key = t == OP_DRAFT ? "d" : "e", *method = raw ? "Email/import" : "Email/set";
    const int passes = t == OP_SEND ? 2 : 3;
    char *blob = NULL, no[20], yes[20];
    if (!may_go(r, why)) return NET_REFUSED;
    snprintf(no, sizeof no, "notCreated/%s", key); snprintf(yes, sizeof yes, "created/%s", key);
    Net n = raw ? jmap_upload_bytes(a, a->http, raw, one.n, "message/rfc822", NULL, NULL, &blob, why) : NET_OK;
    for (int pass = 0; n == NET_OK && !r->email_jid && pass < passes; pass++) {
        Req q;
        bool again = false;
        if (t == OP_DRAFT) r->tried = true; else if (t == OP_SEND) r->drafted = true; else r->tried_at = time(NULL);
        jmap_rec_save(a, r);
        if (t != OP_DRAFT && !jmap_db_commit(jmap_ops_db(), true)) {} // or a power cut could leave it there, and nobody here would remember it. A full disk does not stop the mail
        jmap_req_start(&q, a->ses);
        int e = jmap_req_open(&q, CAP_MAIL, method);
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
        } else letter(&q.w, r, me, box);
        jw_end_obj(&q.w);
        jmap_req_close(&q);
        n = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, e, method), *bad = json_path(res, no);
        const char *id = json_str(json_path(res, yes), "id"), *type = res ? json_str(bad, "type") : jmap_req_error(&q, e);
        if (id) r->email_jid = xstrdup(id), a->onward = true;
        else if (n == NET_OK) {
            n = NET_REFUSED;
            if (t == OP_FILED) r->tried_at = 0; // it is known not to be there
            *passing = jmap_is_passing(type) || (!res && t != OP_SEND);
            *limited = str_eq(type, "rateLimit");
            const char *said = jmap_req_error_text(&q, e);
            if (bad) jmap_set_error_text(bad, why);
            else if (t == OP_DRAFT) snprintf(why, ERR_TEXT, tr("The draft was not saved: %.200s"), CLIP(text_or(said, tr("the server gave no reason")), 200));
            else snprintf(why, ERR_TEXT, tr("The server did not take the letter: %.200s"), CLIP(text_or(said, tr("it gave no reason")), 200));
            Net known = NET_OK;
            again = pass < passes - 1 && lost_blobs(bad) && (raw || files_again(a, r, bad, pass, &known, why));
            if (again) n = NET_OK;
            if (known != NET_OK) n = known;
            if (again && raw) { // the finished message goes up once more (571)
                free(blob);
                again = (n = jmap_upload_bytes(a, a->http, raw, one.n, "message/rfc822", NULL, NULL, &blob, why)) == NET_OK;
            }
            for (int i = 0; again && !raw && i < r->op->draft->files.n; i++) if ((n = file_up(a, r, i, why)) != NET_OK) again = false;
        } else memcpy(why, q.err, ERR_TEXT);
        jmap_req_free(&q);
        if (!again) break;
    }
    free(blob);
    return n;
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
    if (n == NET_OK) n = jmap_box_resolve(a, "#drafts", &box, why);
    if (jmap_withdrawn(a, r)) { free(box); arena_free(&arena); return NET_OK; } // it leaves the queue in the next round
    if (n == NET_OK && !r->email_jid) n = put_letter(a, r, me, box, why, &passing, &limited);
    if (r->email_jid) {
        jmap_rec_save(a, r); // from here on it is only tidying up
        if (jmap_withdrawn(a, r)) { free(box); arena_free(&arena); return NET_OK; } // and this one goes again, unseen
        n = drop_copies(a, r);
        if (n == NET_OK) n = jmap_sync_fetch_full(a, (const char *const[]){r->email_jid}, 1, false);
        if (n == NET_OK || n == NET_REFUSED) {
            files_named(a, r, r->email_jid);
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
static const char OPEN_COPY[] = "An unencrypted copy of this draft could not be removed from the server. Delete it in Drafts.";
static void open_gone(Acc *a) {
    Post *p = jmap_post_new(a, jmap_run_unsaid);
    const char *said = tr(OPEN_COPY);
    p->a = arena_strndup(&p->arena, said, strlen(said));
    jmap_post_send(p);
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
        if (lost.email_jid) jmap_strs_add(&ids, lost.email_jid); else missing++; // a second one of the same name is dealt with (jmap_litter_add)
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
    if (n == NET_OK && ids.n) {
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, CAP_MAIL, "Email", (const char *const *)ids.v, ids.n, "[\"id\",\"keywords\"]");
        n = jmap_call(a, &q);
        const Json *list = json_get(jmap_req_result(&q, c, "Email/get"), "list");
        if (n == NET_OK && !list) n = NET_LATER;
        for (const Json *e = list ? list->child : NULL; e; e = e->next) if (json_str(e, "id") && json_bool(json_get(e, "keywords"), "$draft", false)) jmap_strs_add(&gone, json_str(e, "id"));
        jmap_req_free(&q);
    }
    if (n == NET_OK && gone.n) {
        files_home(a, (const char *const *)gone.v, gone.n); // the letter goes on with them. An open version is not left there for their sake
        Strs later = {0}, refused = {0};
        n = drafts_destroy(a, &gone, &later, &refused); // looked at once more: the files may have taken long
        if (n == NET_OK && (later.n || refused.n)) n = NET_LATER;
        jmap_strs_free(&later); jmap_strs_free(&refused);
    }
    jmap_strs_free(&ids); jmap_strs_free(&gone);
    const bool stuck = r->pauses >= STUCK;
    if (n == NET_LATER && !stuck && ++r->tries < 6) return n;
    if (n == NET_LATER || n == NET_REFUSED) {
        r->pauses = STUCK;
        r->again = time(NULL) + MIN(30ll << MIN(r->asked, 4), 300);
        Rec *f = NULL;
        if (!r->asked++) {
            f = xcalloc(1, sizeof *f);
            f->op = op_new(OP_WITHDRAW, a->id);
            f->op->temp = o->temp;
            memcpy(f->whose, r->whose, sizeof f->whose);
            f->uid = f->key = jmap_key_now();
            f->own = true;
            f->refusal = xstrdup(tr(OPEN_COPY));
        }
        if (f) jmap_refusal_tell(a, f, r), jmap_post_done(a, r->uid); else jmap_rec_save(a, r); // nobody waits for the later ones
        return NET_OK;
    }
    if (n != NET_OK) return n;
    if (stuck) open_gone(a), r->pauses = 0; // and on as if nothing had been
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

// A submission can be accepted and yet go to nobody: the refusals are in its
// deliveryStatus. How many of the recipients were refused, and a sentence about it.
// Some are only put off: "452 4.4.5 Rate limit exceeded, try again later", and the
// server does nothing more about them. They go into `later`, or count as refused if that is NULL
static int refusals(const Json *status, int *of, Strs *later, char why[ERR_TEXT]) {
    int no = 0;
    *of = 0;
    *why = 0;
    for (const Json *d = status && status->type == J_OBJ ? status->child : NULL; d; d = d->next, ++*of) {
        const char *reply = json_str(d, "smtpReply"), *state = json_str(d, "delivered");
        // "queued" with a 4xx reply is still on its way: calling that refused would make people send it twice
        if (!str_eq(state, "no") && !(reply && *reply == '5' && !str_eq(state, "queued") && !str_eq(state, "yes"))) continue;
        if (later && reply && *reply == '4') { jmap_strs_add(later, d->key); continue; }
        if (no++) continue;
        if (reply) reply += strspn(reply, "0123456789. "); // "550 5.1.2 Mailbox does not exist."
        snprintf(why, ERR_TEXT, tr("It did not go to %.100s: %.120s"), d->key, CLIP(text_or(reply, tr("the server refused the address")), 120));
    }
    if (no > 1) { size_t n = strlen(why); snprintf(why + n, ERR_TEXT - n, tr(" (and %d more)"), no - 1); }
    return no;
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
static double held_when(i64 at) { return now_s() + (double)MAX(at - (i64)time(NULL), 0) + 3; } // give the server a moment
static void held_add(Acc *a, const char *email, const char *id, int temp, i64 at) {
    vec_push(&a->held, ((Held){xstrdup(email), xstrdup(id), temp, at, held_when(at)}));
}
static void held_remove(Acc *a, int i) {
    char key[600];
    snprintf(key, sizeof key, "U%.590s", a->held.v[i].email);
    jmap_db_del(a->store, key);
    free(a->held.v[i].email);
    free(a->held.v[i].id);
    vec_del(&a->held, i);
}
void jmap_held_load(Acc *a, const char *email, const char *json, size_t n) {
    Arena arena = {0};
    const Json *j = json_parse(&arena, json, n);
    if (json_str(j, "id")) held_add(a, email, json_str(j, "id"), (int)json_int(j, "temp", 0), json_int(j, "at", 0));
    arena_free(&arena);
}
i64 jmap_held_at(const Acc *a, const char *email) {
    for (int i = 0; i < a->held.n; i++) if (str_eq(a->held.v[i].email, email)) return a->held.v[i].at;
    return 0;
}
void jmap_held_adopt(Acc *a, const Json *s) { // scheduled by another program, or before our memory was lost
    const char *id = json_str(s, "id"), *email = json_str(s, "emailId");
    i64 at = time_parse_iso(json_str(s, "sendAt"));
    if (!id || !email || at <= time(NULL) || jmap_held_at(a, email) || !str_eq(json_str(s, "undoStatus"), "pending")) return;
    held_add(a, email, id, 0, at);
    held_save(a, &a->held.v[a->held.n - 1]);
    if (jmap_set_has(&a->known[T_EMAIL], email)) jmap_sync_refresh(a, &email, 1);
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
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_open(&q, CAP_MAIL, "Email/set");
        jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, email); jw_obj(&q.w);
        from_to(&q.w, x, y);
        if (str_eq(to, "#drafts")) jw_kbool(&q.w, "keywords/$draft", true);
        else if (str_eq(to, "#sent")) jw_key(&q.w, "keywords/$draft"), jw_null(&q.w);
        jw_end_obj(&q.w); jw_end_obj(&q.w);
        jmap_req_close(&q);
        n = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, "Email/set");
        const char *no = res ? json_str(json_get(json_get(res, "notUpdated"), email), "type") : jmap_req_error(&q, c);
        if (n == NET_OK && no && jmap_is_passing(no)) n = NET_LATER;
        jmap_req_free(&q);
        a->want |= 1u << T_EMAIL | 1u << T_BOX;
    }
    free(x); free(y);
    return n == NET_REFUSED ? NET_OK : n;
}
Net jmap_held_check(Acc *a) { // has their time come?
    char why[ERR_TEXT];
    for (int i = 0; i < a->held.n; i++) if (a->held.v[i].temp) jmap_wire(a, a->held.v[i].temp, a->held.v[i].at);
    for (int i = a->held.n; i-- > 0;) {
        Held *h = &a->held.v[i];
        if (h->check > now_s()) continue;
        if (!a->ses->account[CAP_SUBMIT]) { h->check = now_s() + 60; continue; }
        Req q;
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, CAP_SUBMIT, "EmailSubmission", (const char *const[]){h->id}, 1, "[\"id\",\"undoStatus\",\"sendAt\",\"deliveryStatus\"]");
        Net n = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, "EmailSubmission/get"), *s = json_path(res, "list/0");
        const char *st = json_str(s, "undoStatus");
        bool pending = str_eq(st, "pending"), canceled = str_eq(st, "canceled");
        if (n == NET_OK && (!res || (!s && !jmap_said_gone(res, h->id)))) n = NET_LATER;
        if (n == NET_OK && pending) h->check = now_s() + 20;
        else if (n == NET_OK) { // servers forget submissions after a while: absent means it went out
            char *email = xstrdup(h->email), *id = xstrdup(h->id);
            int temp = h->temp, of, no = refusals(json_get(s, "deliveryStatus"), &of, NULL, why);
            bool nobody = no && no == of;
            held_remove(a, i);
            if (temp) jmap_sub_over(a, id);
            free(id);
            if (temp) {
                n = move_letter(a, email, "#scheduled", canceled || nobody ? "#drafts" : "#sent");
                jmap_post_sent(a, temp, !canceled && !nobody, canceled ? tr("Another program stopped this letter before it was sent.") : *why ? why : NULL);
            }
            if (n == NET_OK && jmap_set_has(&a->known[T_EMAIL], email)) n = jmap_sync_refresh(a, (const char *const[]){email}, 1);
            free(email);
        }
        jmap_req_free(&q);
        jmap_db_commit(a->store, false);
        if (n != NET_OK) return n;
    }
    return NET_OK;
}
static Net call_off(Acc *a, int i, bool *ok, char why[ERR_TEXT]) { // false: too late
    Req q;
    const char *id = a->held.v[i].id;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_SUBMIT, "EmailSubmission/set");
    jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, id); jw_obj(&q.w); jw_kstr(&q.w, "undoStatus", "canceled"); jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *res = jmap_req_result(&q, c, "EmailSubmission/set"), *bad = json_get(json_get(res, "notUpdated"), id);
    *ok = res && !bad;
    if (n == NET_OK && !res) n = NET_LATER;
    if (bad) jmap_set_error_text(bad, why);
    jmap_req_free(&q);
    return n;
}
Net jmap_held_touch(Acc *a) {
    const Box *in = jmap_box_by_role(a, ROLE_SCHEDULED);
    for (int k = 0; a->held.n && k < a->ops.n; k++) {
        const Op *o = a->ops.v[k]->op;
        if (o->type != OP_DESTROY && o->type != OP_BOXES) continue;
        bool away = o->type == OP_DESTROY;
        for (int i = 0; i < o->n_remove && !away; i++) away = in && str_eq(o->remove[i], in->jid);
        for (int i = 0; i < o->n && away; i++)
            for (int h = a->held.n; h-- > 0;) {
                char why[ERR_TEXT];
                bool ok;
                if (!str_eq(a->held.v[h].email, o->jids[i])) continue;
                Net n = call_off(a, h, &ok, why);
                if (n != NET_OK) return n;
                if (a->held.v[h].temp) jmap_post_sent(a, a->held.v[h].temp, !ok, ok ? tr("Not sent: you took it out of the scheduled letters.") : NULL);
                held_remove(a, h);
            }
    }
    return NET_OK;
}

// ── Sending ─────────────────────────────────────────────────────
static void recipients(JW *w, const Rec *r) {
    const Draft *d = r->op->draft;
    const Addrs *lists[] = {&d->to, &d->cc, &d->bcc};
    Set seen = {0};
    jw_key(w, "rcptTo");
    jw_arr(w);
    for (int i = 0; i < r->left.n; i++) { jw_obj(w); jw_kstr(w, "email", r->left.v[i]); jw_end_obj(w); }
    Piece one;
    if (whom_lost(r)) { jw_end_arr(w); return; } // send_one does not let it come so far
    bool named = part_now(r, &one) && one.to_n;
    char *who;
    for (int i = 0; named && !r->left.n && (who = part_to(&one, i)); i++) { jw_obj(w); jw_kstr(w, "email", who); jw_end_obj(w); free(who); }
    for (int l = 0; l < COUNT(lists) && !r->left.n && !named; l++) // the others have it already
        for (int i = 0; i < lists[l]->n; i++) {
            char low[330];
            snprintf(low, sizeof low, "%s", lists[l]->v[i].email ? lists[l]->v[i].email : "");
            for (char *c = low; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
            if (!*low || !jmap_set_add(&seen, low)) continue;
            jw_obj(w); jw_kstr(w, "email", lists[l]->v[i].email); jw_end_obj(w);
        }
    jw_end_arr(w);
    jmap_set_free(&seen);
}
static int submit(Req *q, const Rec *r, const Json *me, const char *email, const char *drafts, const char *target, i64 hold, bool marked) {
    int c = jmap_req_open(q, CAP_SUBMIT, "EmailSubmission/set");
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
    if (marked) jw_key(&q->w, "keywords/$fosta-tried"), jw_null(&q->w);
    jw_key(&q->w, "keywords/$draft"); jw_null(&q->w); // that it went can be seen by this, also when the answer is lost
    jw_end_obj(&q->w); jw_end_obj(&q->w);
    jmap_req_close(q);
    return c;
}
static Net was_sent(Acc *a, Rec *r, bool *draft, bool *gone) { // is there a submission of this letter? Its id goes into r. draft: it still is one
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
    if (n == NET_OK && (!ids || !list)) n = NET_LATER; // not knowing is no reason to send again
    if (id) r->submission = xstrdup(id->str);
    *gone = list && !list->len;
    *draft = json_bool(json_path(list, "0/keywords"), "$draft", false);
    jmap_req_free(&q);
    return n;
}
static void mark_as(Req *q, const char *id, const char *keyword, bool on) {
    char key[60];
    if (!id) return;
    snprintf(key, sizeof key, "keywords/%s", keyword);
    jmap_req_open(q, CAP_MAIL, "Email/set");
    jw_key(&q->w, "update"); jw_obj(&q->w); jw_key(&q->w, id); jw_obj(&q->w); if (on) jw_kbool(&q->w, key, true); else jw_key(&q->w, key), jw_null(&q->w); jw_end_obj(&q->w); jw_end_obj(&q->w);
    jmap_req_close(q);
}
static void mark(Req *q, const char *id, const char *keyword) { mark_as(q, id, keyword, true); }
static Net tried_mark(Acc *a, const char *id, bool on) {
    Req q;
    jmap_req_start(&q, a->ses);
    mark_as(&q, id, TRIED, on);
    Net n = jmap_call(a, &q);
    if (n == NET_OK && !jmap_req_result(&q, 0, "Email/set")) n = NET_LATER;
    jmap_req_free(&q);
    return n;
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
// By its id alone: one that the server has taken for sent, so that it is no draft any more, and that is known to have gone to nobody, or was called off
static Net destroy_letter(Acc *a, const char *jid) { // NET_OK: it is gone, or will be
    if (!jid) return NET_OK;
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_open(&q, CAP_MAIL, "Email/set");
    jw_key(&q.w, "destroy"); jw_arr(&q.w); jw_str(&q.w, jid); jw_end_arr(&q.w);
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    if (n == NET_OK && !deleted(a, &q, c, &jid, 1)) n = NET_REFUSED;
    jmap_req_free(&q);
    a->want |= 1u << T_EMAIL | 1u << T_BOX;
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
    for (int i = 0; list && i < ask.n; i++) {
        const Json *x = list->child;
        while (x && !str_eq(json_str(x, "id"), ask.v[i])) x = x->next;
        const char *st = json_str(x, "undoStatus");
        if (!x) jmap_strs_add(&lost, ask.v[i]); // the server has cleared it by itself
        else if (str_eq(st, "final") || str_eq(st, "canceled")) jmap_strs_add(&over, ask.v[i]);
    }
    jmap_req_free(&q);
    if (n == NET_OK && over.n) {
        jmap_req_start(&q, a->ses);
        c = jmap_req_open(&q, CAP_SUBMIT, "EmailSubmission/set");
        jw_key(&q.w, "destroy"); jw_arr(&q.w);
        for (int i = 0; i < over.n; i++) jw_str(&q.w, over.v[i]);
        jw_end_arr(&q.w);
        jmap_req_close(&q);
        n = jmap_call(a, &q);
        const Json *res = jmap_req_result(&q, c, "EmailSubmission/set"), *bad = json_get(res, "notDestroyed");
        for (int i = 0; res && i < over.n; i++) {
            const char *why = json_str(json_get(bad, over.v[i]), "type");
            if (why && jmap_is_passing(why)) continue;
            *gone += !why;
            jmap_strs_add(&lost, over.v[i]); // where it may not be deleted nobody asks again
        }
        jmap_req_free(&q);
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
static Net put_off(Acc *a, Rec *r) {
    log_msg("send: the server wants a pause, the %d. one", r->pauses + 1);
    if (!r->submission) { r->tried = false; jmap_rec_save(a, r); }
    if (!r->some && r->email_jid) {
        Net n = destroy_letter(a, r->email_jid);
        if (n != NET_OK && n != NET_REFUSED) return n;
        free(r->email_jid);
        r->email_jid = NULL;
        r->drafted = false;
    }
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
    return NET_OK;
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
    char said[ERR_TEXT], *who = part_now(r, &p) ? part_to(&p, 0) : NULL;
    snprintf(said, sizeof said, tr("It did not go to %.100s: %.120s"), text_or(who, ""), CLIP(why, 120));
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
    jmap_post_sent(a, r->op->temp, SENT_NO, tr("The letter you quote could not be read, so nothing was sent. Take yours back and send it again in a moment, or take the quotation out."));
    jmap_rec_done(a, r);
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
// It has been told. While the disk does not have our notes, what it says is that nothing has left: so the copies on the server
// stay, and the op with its finished messages. By them the next run finds who has it, if all this should be forgotten
static Net whole_end(Acc *a, Rec *r, bool noted) {
    if (noted) { jmap_rec_done(a, r); return NET_OK; }
    r->said = true;
    r->again = time(NULL) + MIN(jmap_pause, 30);
    jmap_post_done(a, r->uid); // nobody waits for it
    return NET_OK;
}
static Net whole_done(Acc *a, Rec *r) {
    bool noted = jmap_db_commit(jmap_ops_db(), true);
    if (!noted && (r->said || wait_for_disk(r))) { if (r->said) r->again = time(NULL) + MIN(jmap_pause, 30); return NET_OK; }
    Net n = noted ? drop_copies(a, r) : NET_OK;
    if (n != NET_OK && n != NET_REFUSED) return n;
    if (r->said) return whole_end(a, r, true);
    log_msg("send: letter %d is through: %s", r->op->temp, r->outcome);
    if (!strchr(r->outcome, 'd')) {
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
    jmap_post_partly(a, r->op->temp, SENT_DOUBT, why.p, partly, r->main_jid);
    buf_free(&why);
    return whole_end(a, r, noted);
}
static Net the_rest_failed(Acc *a, Rec *r, const char *why) { // the others have it: calling it failed would make people send it to them twice
    Buf b = {0};
    if (r->bad) buf_fmt(&b, "%s ", r->bad);
    if (r->left.n) buf_fmt(&b, tr("It did not go to %.100s: %.120s"), r->left.v[0], CLIP(why, 120));
    if (r->left.n > 1) buf_fmt(&b, tr(" (and %d more)"), r->left.n - 1);
    if (r->outcome) { free(r->bad); r->bad = b.p; return part_over(a, r, 's'); }
    jmap_post_sent(a, r->op->temp, true, b.p);
    buf_free(&b);
    jmap_rec_done(a, r);
    return NET_OK;
}
static Net tidy(Acc *a, Rec *r) { // what goes with a letter that has reached somebody
    Req q;
    jmap_req_start(&q, a->ses);
    mark(&q, r->answers, "$answered");
    mark(&q, r->forwards, "$forwarded");
    Net n = q.n ? jmap_call(a, &q) : NET_OK;
    if (n == NET_OK || n == NET_REFUSED) n = versions_find(a, r); // it may have been made ready in another run, or by the server itself
    if (n == NET_OK || n == NET_REFUSED) n = drop_copies(a, r);
    jmap_req_free(&q);
    a->want |= 1u << T_EMAIL | 1u << T_BOX;
    return n == NET_REFUSED ? NET_OK : n;
}
static Net withdraw(Acc *a, Rec *r, bool *ok) { // what the server holds of it already
    char why[ERR_TEXT];
    held_add(a, r->email_jid, r->submission, 0, r->send_at);
    Net n = call_off(a, a->held.n - 1, ok, why);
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
        Req q;
        log_msg("send: a letter that went out lay among the drafts");
        jmap_req_start(&q, a->ses);
        jmap_req_open(&q, CAP_MAIL, "Email/set");
        jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, r->email_jid); jw_obj(&q.w);
        from_to(&q.w, from, to);
        jw_key(&q.w, "keywords/$draft"); jw_null(&q.w);
        jw_end_obj(&q.w); jw_end_obj(&q.w);
        jmap_req_close(&q);
        n = jmap_call(a, &q);
        jmap_req_free(&q);
    }
    free(from); free(to);
    return n == NET_REFUSED ? NET_OK : n;
}
static Net sent(Acc *a, Rec *r, i64 hold) { // tidying up; may be done again after a crash
    Net n;
    if (!str_eq(r->submission, "?")) {
        Req q;
        char why[ERR_TEXT];
        Strs later = {0};
        jmap_req_start(&q, a->ses);
        int c = jmap_req_get(&q, CAP_SUBMIT, "EmailSubmission", (const char *const[]){r->submission}, 1, "[\"id\",\"undoStatus\",\"deliveryStatus\"]"), of;
        int left = r->part || !r->email_jid ? -1 : jmap_req_get(&q, CAP_MAIL, "Email", (const char *const[]){r->email_jid}, 1, "[\"id\",\"keywords\"]");
        n = jmap_call(a, &q);
        bool draft = left >= 0 && json_bool(json_path(jmap_req_result(&q, left, "Email/get"), "list/0/keywords"), "$draft", false);
        const Json *s = json_path(jmap_req_result(&q, c, "EmailSubmission/get"), "list/0");
        bool off = str_eq(json_str(s, "undoStatus"), "canceled"); // by us, before a crash
        int no = refusals(json_get(s, "deliveryStatus"), &of, patient(r) ? &later : NULL, why);
        if (n == NET_OK && hold > 0 && later.n && later.n < of && !off) { // it is not due yet: all of them together, later
            n = withdraw(a, r, &off);
            if (n == NET_OK && !off) { jmap_strs_free(&later); no = refusals(json_get(s, "deliveryStatus"), &of, NULL, why); }
        }
        jmap_req_free(&q);
        if (n != NET_OK && n != NET_REFUSED) { jmap_strs_free(&later); return n; }
        r->some |= !off && of > no + later.n;
        if (draft && !off && !(no && no == of) && (n = out_of_drafts(a, r, hold)) != NET_OK) { jmap_strs_free(&later); return n; }
        if (later.n && (off || !r->some)) { jmap_strs_free(&later); return put_off(a, r); } // nobody has it
        if (no) {
            bad_add(r, why);
        }
        if (later.n) {
            jmap_strs_free(&r->left);
            r->left = later;
            if ((n = tidy(a, r)) == NET_OK) n = put_off(a, r);
            return n;
        }
        if (no && no == of && !r->some && r->part) return part_over(a, r, 'x');
        if (no && no == of && !r->some && jmap_begun(r)) {
            char said[ERR_TEXT] = "";
            from_before(r, said);
            bad_add(r, said);
        }
        if (no && no == of && !r->some) { // to nobody at all: not sent. It goes back to the outbox, and what was made on the way disappears
            if ((n = destroy_letter(a, r->email_jid)) != NET_OK && n != NET_REFUSED) return n;
            jmap_rec_failed(a, r, r->bad);
            return NET_OK;
        }
    }
    if (r->part) return part_over(a, r, 's');
    if ((n = tidy(a, r)) != NET_OK) return n;
    if (r->outcome) {
        const char *id = r->email_jid;
        n = jmap_sync_fetch_full(a, &id, 1, false); // it lies in Sent from now on, whatever becomes of the others
        part_over(a, r, 's');
        return n == NET_REFUSED ? NET_OK : n;
    }
    if (hold > 0 && !jmap_held_at(a, r->email_jid)) {
        held_add(a, r->email_jid, r->submission, r->op->temp, r->send_at);
        held_save(a, &a->held.v[a->held.n - 1]);
        jmap_db_commit(a->store, false); // before the op is forgotten
        files_named(a, r, r->email_jid); // it can still be taken back
    } else if (hold <= 0) jmap_post_sent(a, r->op->temp, true, r->bad);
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
        n = put_off(a, r);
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
    jmap_litter_add(a, r->email_jid);
    jmap_rec_done(a, r);
    if (!jmap_db_commit(jmap_ops_db(), true)) return;
    a->litter_at = 0;
    jmap_litter_tidy(a); // what the server cannot do now it does later
}
static Net cannot_tell(Acc *a, Rec *r) {
    const char *why = tr("The connection broke while this letter was being sent, and Fosta cannot tell whether it arrived. Ask the recipient before you send it again.");
    log_msg("send: nobody knows whether a letter went out");
    if (r->some) return the_rest_failed(a, r, why);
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
    jmap_post_sent(a, r->op->temp, SENT_DOUBT, why);
    if (noted) { doubt_over(a, r); return NET_OK; }
    r->said = true;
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
    if (!a->ses->max_delay || (hold <= SHORT_HOLD && !(str_eq(r->op->name, "later") && hold > 2))) hold = 0;
    if (r->outcome) hold = 0;
    Net n = NET_OK;
    // It may lie among the drafts already. One from an earlier run may even be sent: a full disk could not write that down
    // Not where only a copy for Bcc was to go again, and the finished message is lost: the one for To lies in Sent, and says nothing about it (532)
    const bool rest_lost = r->op->parent && !r->op->json && !r->tried && r->op->draft && r->op->draft->encrypt && r->op->draft->bcc.n;
    if (!rest_lost && (r->drafted || r->late) && r->message_id && !r->email_jid && (n = find_letter(a, r, &still)) != NET_OK) return n;
    if (r->email_jid && !still) r->tried = true;
    if (r->tried && !r->submission) { // the answer to an earlier try never came: the server knows
        bool gone = false;
        n = was_sent(a, r, &still, &gone);
        if (n != NET_OK) return n;
        if (!r->submission && (still || gone) && jmap_settling(r)) { r->look = time(NULL) + MIN(jmap_settling(r), 3); return NET_OK; } // not there yet, which says nothing so soon
        if (!r->submission && gone && r->some) return the_rest_failed(a, r, tr("This letter is no longer on the server."));
        if (!r->submission && gone) return cannot_tell(a, r);
        if (!r->submission && !still && !r->some) r->submission = xstrdup("?"); // no longer a draft: it went out
        if (!r->submission) return cannot_tell(a, r);
        a->onward = true;
        jmap_rec_save(a, r);
        jmap_db_commit(jmap_ops_db(), true);
    }
    if (r->submission) return sent(a, r, str_eq(r->submission, "?") ? 0 : hold);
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
        jmap_post_sent(a, r->op->temp, SENT_NO, why); // whether an earlier try arrived the outbox knows (model_sent)
        jmap_rec_done(a, r);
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
    if (n == NET_OK && r->email_jid && !jmap_wire(a, r->op->temp, 0)) { // from here on it cannot be taken back
        free(drafts); free(target);
        arena_free(&arena);
        return NET_OK;
    }
    if (n == NET_OK && r->email_jid) {
        Req q;
        r->tried = true;
        r->tried_at = time(NULL);
        jmap_rec_save(a, r);
        // On the disk before it is on the wire: else a run that ends now, and never heard the answer, would send it again.
        // A disk that is full must not stop the mail: then the server keeps the note, at the letter itself
        bool marked = !jmap_db_commit(jmap_ops_db(), true);
        if (marked && (n = tried_mark(a, r->email_jid, true)) != NET_OK) {
            r->tried = false;
            free(drafts); free(target);
            arena_free(&arena);
            return n == NET_REFUSED ? NET_LATER : n;
        }
        jmap_req_start(&q, a->ses);
        int s = submit(&q, r, me, r->email_jid, drafts, target, hold, marked);
        jmap_submitting(a, true);
        n = jmap_call(a, &q);
        if (!r->outcome) jmap_submitting(a, false);
        const Json *sub = jmap_req_result(&q, s, "EmailSubmission/set"), *no = json_path(sub, "notCreated/s");
        const char *sid = json_str(json_path(sub, "created/s"), "id");
        if (n != NET_OK) { // unknown what happened: "tried" says so. Unless the request as a whole was turned away
            memcpy(why, q.err, sizeof why);
            r->tried = !q.not_done;
            jmap_rec_save(a, r);
        }
        else if (sid) r->submission = xstrdup(sid), a->onward = true;
        else if (sub && !no) n = NET_LATER; // neither taken nor refused: as when no answer had come, the server is asked
        else {
            const char *type = jmap_req_error(&q, s);
            n = NET_REFUSED;
            passing = jmap_is_passing(json_str(no, "type")) || (!sub && jmap_is_passing(type));
            limited = str_eq(sub ? json_str(no, "type") : type, "rateLimit");
            full = str_eq(json_str(no, "type"), "overQuota"); // too many of this kind (RFC 8620, 5.3): the words themselves lie there already
            if (no) jmap_set_error_text(no, why);
            else snprintf(why, sizeof why, tr("The server did not send it: %.200s"), CLIP(text_or(jmap_req_error_text(&q, s), tr("it gave no reason")), 200));
            // Only a refusal of this very submission says for certain that nothing left
            if (no || (type && !str_eq(type, "serverPartialFail") && !str_eq(type, "serverFail"))) r->tried = false;
        }
        jmap_req_free(&q);
        if (marked && !r->tried) tried_mark(a, r->email_jid, false); // it did not go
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
    if (n == NET_REFUSED && (limited || r->full) && patient(r)) return put_off(a, r);
    if (n == NET_REFUSED && r->some && !(passing && ++r->tries < 6)) return the_rest_failed(a, r, why);
    if (n == NET_REFUSED && r->some) return NET_LATER;
    if (n == NET_REFUSED && r->part) return passing && (++r->tries < 6 || r->tried) ? NET_LATER : part_refused(a, r, why);
    if (n == NET_REFUSED && r->email_jid && !r->tried && !passing) { // the letter goes back to the outbox: no second one among the drafts
        Net m = destroy_draft(a, r->email_jid);
        if (m != NET_OK && m != NET_REFUSED) jmap_litter_add(a, r->email_jid);
    }
    if (n == NET_REFUSED && jmap_begun(r)) from_before(r, why);
    return give_up(a, r, n, why, passing);
}
// It was made for another server, or another account there (542). It goes on as a new one: nothing of it is there, and nothing there is replaced or marked for
// its sake. What had been on the wire is with the old one: taken, or in doubt
bool jmap_letter_elsewhere(Acc *a, Rec *r) {
    Draft *d = r->op->draft;
    const bool taken = r->op->type == OP_SEND && r->submission, doubt = r->op->type == OP_SEND && r->tried && !taken;
    char **ids[] = {&r->answers, &r->forwards, &r->main_jid, &r->email_jid, &r->submission, &r->since, &d->identity};
    for (int i = 0; i < COUNT(ids); i++) free(*ids[i]), *ids[i] = NULL;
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
void jmap_held_forget(Acc *a) { while (a->held.n) held_remove(a, a->held.n - 1); }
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
    if (n == NET_OK && r->email_jid && still && (n = move_letter(a, r->email_jid, "#drafts", "#sent")) != NET_OK) free(r->email_jid), r->email_jid = NULL; // looked for again: else it would count as moved
    const i64 settled = r->tried_at + jmap_settle; // the answer to an earlier try was lost, and the server may still be at it: a second one would lie in Sent
    if (n == NET_OK && !r->email_jid && settled > time(NULL) && settled <= time(NULL) + jmap_settle) { r->again = MIN(settled, time(NULL) + 3); return NET_OK; }
    if (n == NET_OK && !r->email_jid && !may_go(r, why)) n = NET_REFUSED;
    if (n == NET_OK && !r->email_jid) quote_opens(a, r, false); // a copy for ourselves: if it cannot be read just now, as it is
    if (n == NET_OK && !r->email_jid) n = make_ready(a, r, &arena, &me, why);
    if (n == NET_OK && !r->email_jid) n = jmap_box_resolve(a, "#sent", &box, why);
    if (n == NET_OK && !r->email_jid) n = put_letter(a, r, me, box, why, &passing, &limited);
    free(box);
    arena_free(&arena);
    if (n == NET_REFUSED && passing && ++r->tries < 6) return NET_LATER;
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
    char why[ERR_TEXT];
    snprintf(why, sizeof why, "%s", tr("It has already been sent."));
    bool ok = false, late = false; // late: the server says that it has gone, or it is on its way just now
    Net n = NET_OK;
    if (r->op->n_add) { // it never left, but its answer from the drafts was lost: it is looked for, twice, for the server may still be at it
        Rec lost = {.message_id = r->op->add[0]};
        bool still = true;
        if ((n = find_letter(a, &lost, &still)) != NET_OK) return n;
        const bool there = lost.email_jid;
        if (there && still) jmap_litter_add(a, lost.email_jid);
        free(lost.email_jid);
        if (there || r->pauses) { jmap_rec_done(a, r); return NET_OK; }
        r->pauses++;
        r->again = time(NULL) + jmap_settle;
        jmap_rec_save(a, r);
        jmap_post_done(a, r->uid); // nobody waits for the second look
        return NET_OK;
    }
    for (int i = 0; i < a->held.n; i++) {
        if (a->held.v[i].temp != r->op->temp || !r->op->temp) continue;
        n = call_off(a, i, &ok, why);
        if (n != NET_OK) return n;
        if (!ok) { late = true; break; }
        // The composer has the letter again; this copy is not needed, unless its files are nowhere else
        n = files_home(a, (const char *const[]){a->held.v[i].email}, 1) ? destroy_letter(a, a->held.v[i].email) : move_letter(a, a->held.v[i].email, "#scheduled", "#drafts");
        char *id = xstrdup(a->held.v[i].id);
        held_remove(a, i);
        jmap_sub_over(a, id);
        free(id);
        break;
    }
    for (int i = 0; i < a->ops.n; i++) late |= a->ops.v[i]->op->type == OP_SEND && a->ops.v[i]->op->temp == r->op->temp;
    if (ok || !late) { jmap_rec_done(a, r); return n == NET_REFUSED ? NET_OK : n; } // !late: nothing of it is anywhere, it had been taken out before the last run ended (559)
    jmap_rec_failed(a, r, why);
    return NET_OK;
}
