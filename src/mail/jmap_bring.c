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
    double since; // the first of the bad ones: of a server that is there and does not give this one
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
bool jmap_goes_soon(Acc *a, const char *id) { // this letter is on its way out of here, or to be deleted: it is not one that stays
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
// Is this the letter that was meant? By its size and its name: neither ever changes (RFC 8621, 4.1.1), and another name is another letter. One that never had a name goes by when it came; and where
// its id says nothing (by_id false), by its subject as well: several may have come in one second, and the one that is meant may be gone
static bool the_one(const Json *e, const Json *meant, bool by_id) {
    const char *is = mid_of(e), *mid = json_str(meant, "mid"), *came = json_str(e, "receivedAt");
    const i64 size = json_int(e, "size", -1), was = json_int(meant, "size", 0);
    if (!jmap_as_long(size, was) || (size != was && !is && !by_id)) return false; // it may have come here a moment ago, and is known by the size that it had before (1128). Two without a name are as long as each other only by chance
    if ((is || mid) && !(is && mid && str_eq(is, mid))) return false;
    if (is && by_id) return true;
    char *subject = by_id ? NULL : str_line(xstrdup(json_str(e, "subject") ? json_str(e, "subject") : ""));
    const bool same = (by_id || str_eq(subject ? subject : "", json_str(meant, "subject") ? json_str(meant, "subject") : "")) && (is || (came && time_parse_iso(came) == json_int(meant, "date", 0)));
    free(subject);
    return same;
}
enum { PAGE = 50 };
static const char PROPS[] = "[\"id\",\"blobId\",\"size\",\"messageId\",\"receivedAt\",\"keywords\",\"mailboxIds\",\"subject\"]";
// ── The same letter, though a server has written it anew ───────
// James gives a letter with parts an empty line more before the first part, and one at the end. The original is deleted on this word, so line ends may differ only where they say nothing: in
// headers, in written text, and outside the parts. What is encoded may have other lines, for they are no part of it (base64), and all else is compared byte for byte
typedef struct { const char *p; size_t n; } Span;
static Span line_of(Span *s) { // the next line, without its end
    const char *nl = s->n ? memchr(s->p, '\n', s->n) : NULL;
    const size_t all = nl ? (size_t)(nl - s->p) + 1 : s->n, n = all - (nl != NULL);
    const Span l = {s->p, n && nl && s->p[n - 1] == '\r' ? n - 1 : n};
    s->p += all, s->n -= all;
    return l;
}
static bool lines_same(Span a, Span b, bool empty) { // empty: lines with nothing in them do not count
    for (;;) {
        Span x = {0}, y = {0};
        while (a.n) { x = line_of(&a); if (x.n || !empty) break; }
        while (b.n) { y = line_of(&b); if (y.n || !empty) break; }
        if (x.n != y.n || (x.n && memcmp(x.p, y.p, x.n)) || (!empty && !a.n != !b.n)) return false;
        if (!a.n && !b.n) return true;
    }
}
static bool is_space(char c) { return c == '\r' || c == '\n' || c == ' ' || c == '\t'; }
static bool code_same(Span a, Span b) { // base64, however it is broken into lines
    size_t i = 0, k = 0;
    for (;;) {
        while (i < a.n && is_space(a.p[i])) i++;
        while (k < b.n && is_space(b.p[k])) k++;
        if (i == a.n || k == b.n) return i == a.n && k == b.n;
        if (a.p[i++] != b.p[k++]) return false;
    }
}
static bool bytes_same(Span a, Span b) { return a.n == b.n && (!a.n || !memcmp(a.p, b.p, a.n)); }
static Span no_empty_end(Span s) { // without the empty lines at its end
    while (s.n && s.p[s.n - 1] == '\n') s.n--, s.n -= s.n && s.p[s.n - 1] == '\r';
    return s;
}
static Span head_of(Span *s) { // and s is what comes after the empty line
    const Span all = *s;
    while (s->n) { const char *at = s->p; if (!line_of(s).n) return (Span){all.p, (size_t)(at - all.p)}; }
    return all;
}
static bool field(Span head, const char *name, Buf *out) { // all of it, unfolded; false: it is not there, or twice
    bool mine = false;
    int n = 0;
    while (head.n) {
        const Span l = line_of(&head);
        if (l.n && (*l.p == ' ' || *l.p == '\t')) { if (mine) buf_add(out, l.p, l.n); continue; }
        const size_t k = strlen(name);
        mine = l.n > k && l.p[k] == ':' && !strncasecmp(l.p, name, k);
        if (mine) buf_add(out, l.p + k + 1, l.n - k - 1), n++;
    }
    buf_add(out, "", 0);
    return n == 1;
}
static void parameter(const char *s, const char *name, Buf *out) { // of a Content-Type
    for (s = strchr(s, ';'); s; s = strchr(s, ';')) {
        s += 1 + strspn(s + 1, " \t");
        const size_t k = strlen(name);
        const bool is = !strncasecmp(s, name, k) && s[k + strspn(s + k, " \t")] == '=';
        s += strcspn(s, "=;\"");
        if (*s == '=') s += 1 + strspn(s + 1, " \t");
        if (*s == '"') { for (s++; *s && *s != '"'; s++) { if (*s == '\\' && s[1]) s++; if (is) buf_ch(out, *s); } }
        else { const size_t n = strcspn(s, "; \t"); if (is) buf_add(out, s, n); s += n; }
        if (is) return;
    }
}
static bool until_mark(Span *s, const char *mark, Span *part, bool *last) { // the bytes before the next line "--mark", without the line end that belongs to it; false: there is no such line
    const char *from = s->p;
    const size_t k = strlen(mark);
    while (s->n) {
        const char *at = s->p;
        const Span l = line_of(s);
        if (l.n < k + 2 || memcmp(l.p, "--", 2) || memcmp(l.p + 2, mark, k)) continue;
        size_t n = k + 2;
        *last = l.n >= k + 4 && !memcmp(l.p + k + 2, "--", 2);
        if (*last) n += 2;
        while (n < l.n && (l.p[n] == ' ' || l.p[n] == '\t')) n++;
        if (n < l.n) continue;
        *part = (Span){from, (size_t)(at - from)};
        if (part->n && part->p[part->n - 1] == '\n') part->n--, part->n -= part->n && part->p[part->n - 1] == '\r';
        return true;
    }
    return false;
}
static bool part_same(Span a, Span b, int depth, bool whole) { // whole: the letter itself, which may have an empty line more at its end
    const Span ha = head_of(&a), hb = head_of(&b);
    if (!lines_same(ha, hb, false)) return false;
    Buf type = {0}, way = {0}, mark = {0};
    const bool typed = field(ha, "Content-Type", &type), coded = field(ha, "Content-Transfer-Encoding", &way);
    const char *t = type.p ? type.p + strspn(type.p, " \t") : "", *w = way.p ? way.p + strspn(way.p, " \t") : "";
    const bool written = !way.n || (coded && (!strncasecmp(w, "7bit", 4) || !strncasecmp(w, "8bit", 4) || !strncasecmp(w, "quoted-printable", 16)));
    bool same = false;
    if (typed && !strncasecmp(t, "multipart/", 10) && depth < 20) parameter(t, "boundary", &mark);
    if (mark.n) {
        Span x, y;
        bool lx = false, ly = false, first = true;
        for (;;) {
            const Span ra = a, rb = b;
            const bool is = until_mark(&a, mark.p, &x, &lx), its = until_mark(&b, mark.p, &y, &ly);
            if (!is || !its) { same = is == its && bytes_same(ra, rb); break; } // it was cut off there
            same = lx == ly && (first ? lines_same(x, y, true) : part_same(x, y, depth + 1, false));
            first = false;
            if (!same) break;
            if (lx) { same = lines_same(a, b, true); break; } // behind the last one
        }
    } else if (coded && !strncasecmp(w, "base64", 6)) same = code_same(a, b);
    else if (written && (!type.n || (typed && !strncasecmp(t, "text/", 5)))) same = whole ? lines_same(no_empty_end(a), no_empty_end(b), false) : lines_same(a, b, false);
    else same = bytes_same(a, b);
    buf_free(&type); buf_free(&way); buf_free(&mark);
    return same;
}
bool jmap_same_words(const Buf *a, const Buf *b) {
    const Span x = {a->p, a->n}, y = {b->p, b->n};
    return bytes_same(x, y) || part_same(x, y, 0, true);
}
static void sized(Req *q, const char *box, i64 size, int most, int from, const char *props) { // Email/query and Email/get of those that are as long, a page of them
    int c = jmap_req_open(q, CAP_MAIL, "Email/query");
    jw_key(&q->w, "filter"); jw_obj(&q->w);
    if (box) jw_kstr(&q->w, "inMailbox", box);
    jw_kint(&q->w, "minSize", size); jw_kint(&q->w, "maxSize", size + LINE_ENDS + 1);
    jw_end_obj(&q->w);
    if (from) jw_kint(&q->w, "position", from);
    jw_kint(&q->w, "limit", MIN(PAGE, most));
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
    const Json *boxes = json_get(meant, "boxes");
    int hits = 0;
    // By its id; and where that is gone or names another one by now, for a server gives new ones when conversations are joined, by what it is: the only one, or the only one where the person saw it
    for (int pass = 0; pass < 3 && hits != 1 && !*err; pass++) for (int from = hits = 0, more = 1; more && !*err;) {
        Req q;
        jmap_req_start(&q, s);
        if (pass) sized(&q, NULL, json_int(meant, "size", 0), s->max_get, from, PROPS); else jmap_req_get(&q, CAP_MAIL, "Email", &jid, 1, PROPS);
        const Net n = jmap_req_send(&q, a, h, s->auth);
        const Json *res = n == NET_OK ? jmap_req_result(&q, pass > 0, "Email/get") : NULL, *list = json_get(res, "list"), *page = pass ? json_get(jmap_req_result(&q, 0, "Email/query"), "ids") : NULL;
        if (n != NET_OK) memcpy(err, q.err, sizeof err);
        else if (!list || (pass && !page) || (!pass && !list->child && !jmap_said_gone(res, jid))) snprintf(err, sizeof err, "%s", tr("The server gave no answer to this."));
        for (const Json *e = list ? list->child : NULL; e; e = e->next) {
            bool in = pass < 2;
            for (const Json *b = !in && boxes ? boxes->child : NULL; b; b = b->next) in |= b->type == J_STR && json_bool(json_get(e, "mailboxIds"), b->str, false);
            if (!in || !json_str(e, "id") || !json_str(e, "blobId") || !the_one(e, meant, !pass) || hits++) continue;
            JW w = {0};
            jw_obj(&w);
            if (mid_of(e)) jw_kstr(&w, "mid", mid_of(e));
            jw_kstr(&w, "receivedAt", json_str(e, "receivedAt"));
            Buf words = {0};
            if (json_get(e, "keywords")) json_write(json_get(e, "keywords"), &words); else buf_str(&words, "{}");
            jw_key(&w, "keywords"); jw_raw(&w, words.p);
            jw_end_obj(&w);
            buf_free(&words);
            free(now), free(blob), free(id);
            now = w.b.p, blob = xstrdup(json_str(e, "blobId")), id = xstrdup(json_str(e, "id")), size = json_int(e, "size", 0);
        }
        more = page ? page->len : 0, from += more;
        jmap_req_free(&q);
    }
    none = !*err && hits != 1;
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
    enum { GIVE_UP = 8 };
    Bring *b = of(a, r);
    const i64 t = time(NULL);
    if (b->at > ASKED) return;
    if (x->how == BRING_LIVE) { if (b->at == ASK) r->again = 0; return; }
    if (x->how == BRING_KEEP) { r->op->copy = true, jmap_rec_save(a, r); if (b->at == ASKED) b->at = ASK, r->again = 0; return; }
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
        if (!b->bad++) b->since = now_s();
        if (b->bad >= GIVE_UP && now_s() - b->since >= atomic_load(&jmap_busy)) b->at = NOT, r->again = 0;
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
    p->uid = r->uid, p->num = r->op->from, p->flag = b->bytes, p->x = r->op->copy;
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
        if ((a->blind && jmap_blind_holds(a, r)) || (r->unsaid && r->aside > now_s())) { next = MIN(next, MAX(r->aside, now_s() + 2)); continue; }
        if (any && held_back(a, r)) continue;
        if (!ready(r) && idle(r)) { if (!asked) asked = room(a, size_of(r)) ? 1 : -1; if (asked < 0) continue; }
        next = MIN(next, now_s() + (double)MAX(r->again - time(NULL), 0));
    }
    return next;
}
static Net later(Acc *a, Rec *r, Net n, const char *why) { // the server says no, and that may pass: this one waits, and nothing else does
    if (n != NET_REFUSED) return n;
    log_msg("bring: %s", why);
    r->again = time(NULL) + MIN(2 << MIN(r->tries, 6), 120);
    const bool more = jmap_once_more(a, r);
    r->aside = 0; // it stands in nobody's way
    return more ? NET_OK : NET_REFUSED;
}
static void failed(Acc *a, Rec *r, const char *why) { char text[ERR_TEXT]; snprintf(text, sizeof text, "%s", why); jmap_rec_failed(a, r, text); a->want |= 1u << T_BOX, a->boxes_hash = 0; } // why may lie in r. The numbers are told also when they are as before: here the letter was counted already
// What an order of ours has made bears a mark until the order is over, one that nobody else can know: so it is found when the answer was lost, and nothing else is ever taken for it, were it
// the same to the byte. sure: this server keeps such marks, and so "none" means that there is none
void jmap_came_mark(const Rec *r, char out[48]) { snprintf(out, 48, CAME_KEYWORD "%llx", (unsigned long long)r->key); }
static void mark_name(const Rec *r, char out[48]) { snprintf(out, 48, CAME_KEYWORD "%llx", (unsigned long long)r->key); }
// Which of the letters here is this very one? In box, NULL: anywhere. With its bytes they are compared; else its name, its size and its subject have to do. others: those that only look like it
static Net look(Acc *a, const char *box, const char *mid, i64 size, const Buf *data, const Strs *no, char **id, Strs *others, const Rec *by, bool *ours, char why[ERR_TEXT]) { // ours: it bears the mark of this order, which was carried out just after it had been asked for (marked)
    static const char SHORT[] = "[\"id\",\"messageId\",\"size\",\"blobId\",\"keywords\",\"receivedAt\",\"subject\"]";
    char mark[48];
    Arena arena = {0};
    const Json *meant = data ? NULL : json_parse(&arena, by->op->json, strlen(by->op->json));
    mark_name(by, mark);
    const int most = a->ses->max_get;
    Net n = NET_OK;
    for (int from = 0, more = 1; more && !*id && n == NET_OK;) {
        Req q;
        jmap_req_start(&q, a->ses);
        sized(&q, box, size, most, from, SHORT);
        n = jmap_call(a, &q);
        if (n != NET_OK) memcpy(why, q.err, ERR_TEXT);
        const Json *got = jmap_req_result(&q, 1, "Email/get"), *list = json_get(got, "list"), *page = json_get(jmap_req_result(&q, 0, "Email/query"), "ids");
        more = page ? page->len : 0;
        from += more;
        if (n == NET_OK && (!list || !page)) n = NET_REFUSED, snprintf(why, ERR_TEXT, "%s", tr("The server gave no answer to this."));
        for (const Json *e = n == NET_OK && list ? list->child : NULL; e && !*id && n == NET_OK; e = e->next) {
            const char *is = json_str(e, "id"), *name = mid_of(e), *blob = json_str(e, "blobId");
            if (is && jmap_as_long(json_int(e, "size", 0), size) && json_bool(json_get(e, "keywords"), mark, false)) { *id = xstrdup(is), *ours = a->keeps_marks = true; continue; }
            if (!is || !jmap_as_long(json_int(e, "size", 0), size) || (name && mid && !str_eq(name, mid)) || (!data && (!name || !mid)) || (no && jmap_strs_has(no, is))) continue;
            if (jmap_goes_soon(a, is)) { if (others) jmap_strs_add(others, is); continue; } // should it stay after all, it is not the one that is made now
            Buf file = {0};
            if (!data) { if (the_one(e, meant, false)) *id = xstrdup(is); } // two letters may have one name, and be as long
            else if (!blob || !jmap_download(a, a->http, blob, "message.eml", "message/rfc822", &file, why)) n = NET_REFUSED; // not knowing is not "it is another one"
            else if (jmap_same_words(&file, data)) *id = xstrdup(is);
            else if (others) jmap_strs_add(others, is);
            buf_free(&file);
        }
        jmap_req_free(&q);
    }
    arena_free(&arena);
    return n;
}
static Net marked(Acc *a, const Rec *r, i64 size, char **id, bool *sure, char why[ERR_TEXT]) {
    char mark[48];
    Req q;
    mark_name(r, mark);
    jmap_req_start(&q, a->ses);
    const int c = jmap_req_open(&q, CAP_MAIL, "Email/query");
    jw_key(&q.w, "filter"); jw_obj(&q.w); jw_kstr(&q.w, "hasKeyword", mark); jw_end_obj(&q.w);
    jw_kint(&q.w, "limit", MIN(PAGE, a->ses->max_get));
    jmap_req_close(&q);
    const int g = jmap_req_open(&q, CAP_MAIL, "Email/get");
    jmap_req_ref(&q, "#ids", c, "Email/query", "/ids");
    jw_key(&q.w, "properties"); jw_raw(&q.w, "[\"id\",\"size\",\"keywords\"]");
    jmap_req_close(&q);
    Net n = jmap_call(a, &q);
    const Json *ids = jmap_req_result(&q, c, "Email/query"), *list = json_get(jmap_req_result(&q, g, "Email/get"), "list");
    const char *no = ids ? NULL : jmap_req_error(&q, c);
    if (n != NET_OK) memcpy(why, q.err, ERR_TEXT);
    else if (ids ? !list : !no || jmap_is_passing(no)) n = NET_REFUSED, snprintf(why, ERR_TEXT, "%s", tr("The server gave no answer to this."));
    for (const Json *e = n == NET_OK && list ? list->child : NULL; e && !*id; e = e->next) if (json_str(e, "id") && json_bool(json_get(e, "keywords"), mark, false) && jmap_as_long(json_int(e, "size", -1), size)) *id = xstrdup(json_str(e, "id"));
    *sure = *id || (ids && a->keeps_marks);
    jmap_req_free(&q);
    return n;
}
// Once it is on the disk for certain that their orders are over: a power cut that brought such an order back would leave nothing to know its letter by. Until then, and until the server has
// taken the mark off, a note says so, "op-over/ACCOUNT/JID", written with the end of the order: else a run that ends in between would leave the mark for good. Both there: the order is not over
static void over_key(const Acc *a, const char *jid, char out[600]) { snprintf(out, 600, "op-over/%d/%.500s", a->id, jid); }
static void over_add(Acc *a, const char *jid, const char *mark) {
    if (jmap_strs_has(&a->over_ids, jid)) return;
    jmap_strs_add(&a->over_ids, jid), jmap_strs_add(&a->over_marks, mark);
}
static void over_read(Acc *a) { // those of the run before, but for the ones whose order a power cut has brought back: their mark comes off when that is over
    Strs in = {0}, out[2] = {0};
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->incoming.n; i++) { char mark[48]; mark_name(a->incoming.v[i], mark); jmap_strs_add(&in, mark); }
    for (int i = 0; i < a->ops.n; i++) { char mark[48]; mark_name(a->ops.v[i], mark); jmap_strs_add(&in, mark); }
    for (int i = a->over_late.n; i-- > 0;) {
        const char *mark = strchr(a->over_late.v[i], ' '); // "mark jid", the mark has no space
        char *word = xstrndup(a->over_late.v[i], (size_t)(mark - a->over_late.v[i]));
        if (!jmap_strs_has(&in, word)) {
            jmap_strs_add(&out[0], mark + 1), jmap_strs_add(&out[1], word);
            free(a->over_late.v[i]);
            vec_del(&a->over_late, i);
        }
        free(word);
    }
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < out[0].n; i++) over_add(a, out[0].v[i], out[1].v[i]);
    for (int i = 0; i < 2; i++) jmap_strs_free(&out[i]);
    jmap_strs_free(&in);
}
void jmap_over_forget(Acc *a) { // the account goes, or is another one there by now
    char key[600];
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->over_late.n; i++) over_key(a, strchr(a->over_late.v[i], ' ') + 1, key), jmap_db_del(jmap_ops_db(), key);
    jmap_strs_free(&a->over_late);
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < a->over_ids.n; i++) over_key(a, a->over_ids.v[i], key), jmap_db_del(jmap_ops_db(), key);
    jmap_strs_free(&a->over_ids); jmap_strs_free(&a->over_marks);
}
Net jmap_bring_unmark(Acc *a) { // NET_OFFLINE: nobody has looked who is there over this connection (Acc.stranger). It is looked, and then it is done
    over_read(a);
    const int n = MIN(a->over_ids.n, a->ses->max_set);
    if (!n || now_s() < a->over_at || !jmap_db_commit(jmap_ops_db(), true)) return NET_OK; // a full disk may have kept back that they are over
    Order q;
    jmap_req_start(&q, a->ses);
    const int c = jmap_order_open(&q, CAP_MAIL, "Email/set");
    jw_key(&q.w, "update"); jw_obj(&q.w);
    for (int i = 0; i < n; i++) { char path[70]; snprintf(path, sizeof path, "keywords/%s", a->over_marks.v[i]); jw_key(&q.w, a->over_ids.v[i]); jw_obj(&q.w); jw_key(&q.w, path); jw_null(&q.w); jw_end_obj(&q.w); }
    jw_end_obj(&q.w);
    jmap_req_close(&q);
    const Net r = jmap_order(a, &q);
    if (r == NET_OFFLINE && a->stranger) { jmap_req_free(&q); return r; }
    a->bar = BAR_NONE; // nothing else waits for that
    const Json *res = r == NET_OK ? jmap_req_result(&q, c, "Email/set") : NULL;
    for (int i = n; res && i-- > 0;) {
        const Json *no = json_get(json_get(res, "notUpdated"), a->over_ids.v[i]);
        if (no && jmap_is_passing(json_str(no, "type"))) continue;
        char key[600];
        over_key(a, a->over_ids.v[i], key);
        jmap_db_del(jmap_ops_db(), key); // it is off, or the letter is gone, or it may not be done here
        free(a->over_ids.v[i]); vec_del(&a->over_ids, i); free(a->over_marks.v[i]); vec_del(&a->over_marks, i);
    }
    a->over_at = a->over_ids.n ? now_s() + 60 : 0; // no answer, or a busy server: later, and by the note in the next run as well
    jmap_db_commit(jmap_ops_db(), false);
    jmap_req_free(&q);
    return NET_OK;
}
static void new_one(const Acc *a, JW *w, const Rec *r, const char *box, const Json *there) { // where it is to lie, and with what the old one had
    char mark[48];
    mark_name(r, mark);
    Arena arena = {0};
    const Json *how = json_parse(&arena, r->op->json, strlen(r->op->json)), *on = json_get(how, "on"), *off = json_get(how, "off"), *words = json_get(there, "keywords");
    jw_key(w, "mailboxIds"); jw_obj(w); jw_kbool(w, box, true); jw_end_obj(w);
    jw_key(w, "keywords"); jw_obj(w);
    for (const Json *k = words && words->type == J_OBJ ? words->child : NULL; k; k = k->next) {
        bool goes = json_bool(words, k->key, false) && !str_starts(k->key, PART_KEYWORD) && !str_istarts(k->key, CAME_KEYWORD) && !str_istarts(k->key, "$has"); // the last: a server's own marks
        for (const Json *x = off ? off->child : NULL; x; x = x->next) goes &= !str_ieq(x->str, k->key);
        for (const Json *x = on ? on->child : NULL; x; x = x->next) goes &= !str_ieq(x->str, k->key);
        if (goes) jw_kbool(w, k->key, true);
    }
    for (const Json *x = on ? on->child : NULL; x; x = x->next) if (x->type == J_STR) jw_kbool(w, x->str, true);
    if (!a->no_marks) jw_kbool(w, mark, true);
    jw_end_obj(w);
    if (json_str(there, "receivedAt")) jw_kstr(w, "receivedAt", json_str(there, "receivedAt"));
    arena_free(&arena);
}
static Net put_beside(Acc *a, const char *id, const char *box, bool *passes, char why[ERR_TEXT]) { // it lies here in another mailbox, and the server wants no second one. passes: it may only be busy
    Order q;
    char path[600];
    jmap_req_start(&q, a->ses);
    int c = jmap_order_open(&q, CAP_MAIL, "Email/set");
    snprintf(path, sizeof path, "mailboxIds/%.500s", box);
    jw_key(&q.w, "update"); jw_obj(&q.w); jw_key(&q.w, id); jw_obj(&q.w); jw_kbool(&q.w, path, true); jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    Net n = jmap_order(a, &q);
    const Json *res = jmap_req_result(&q, c, "Email/set"), *bad = json_path(json_get(res, "notUpdated"), id);
    if (n != NET_OK) memcpy(why, q.err, ERR_TEXT);
    else if (!res || bad) {
        const char *type = res ? json_str(bad, "type") : jmap_req_error(&q, c);
        n = NET_REFUSED, *passes = jmap_is_passing(type) || (!res && !type);
        jmap_set_error_text(bad, why);
    }
    jmap_req_free(&q);
    return n;
}
typedef struct { Rec *r; char *id; bool theirs; i64 size, date; } Came; // theirs: it had been here before. size, date: what the server says of it
// The server has said that they are here. That is asked once more, for on this the old ones go; and those that are not wait for their next try
static Net are_here(Acc *a, Came *v, int n, const char *box) {
    const char *ids[64];
    char why[ERR_TEXT] = "";
    int k = 0;
    for (int i = 0; i < n; i++) if (v[i].id) ids[k++] = v[i].id;
    if (!k) return NET_OK;
    Req q;
    jmap_req_start(&q, a->ses);
    int c = jmap_req_get(&q, CAP_MAIL, "Email", ids, k, "[\"id\",\"mailboxIds\",\"size\",\"keywords\",\"receivedAt\"]");
    Net r = jmap_call(a, &q);
    const Json *list = json_get(jmap_req_result(&q, c, "Email/get"), "list");
    for (int i = 0; i < n && r == NET_OK; i++) {
        if (!v[i].id) continue;
        bool is = false, whole = true;
        char mark[48];
        mark_name(v[i].r, mark);
        for (const Json *e = list ? list->child : NULL; e; e = e->next) {
            if (!str_eq(json_str(e, "id"), v[i].id) || (box && !json_bool(json_get(e, "mailboxIds"), box, false))) continue;
            is = whole = jmap_as_long(json_int(e, "size", -1), size_of(v[i].r));
            v[i].size = json_int(e, "size", 0), v[i].date = json_str(e, "receivedAt") ? time_parse_iso(json_str(e, "receivedAt")) : 0;
            if (!v[i].theirs) a->keeps_marks |= json_bool(json_get(e, "keywords"), mark, false);
        }
        if (is) continue;
        snprintf(why, sizeof why, "%s", whole ? tr("The server gave no answer to this.") : tr("It did not get there as it was, so the old one stays."));
        if (later(a, v[i].r, NET_REFUSED, why) == NET_REFUSED) failed(a, v[i].r, why);
        free(v[i].id);
        v[i].id = NULL;
    }
    jmap_req_free(&q);
    return r;
}
extern atomic_int jmap_linger; // jmap_ops.c
// The old one may go now. Its order and the end of this one are one record, so no crash can lose either. So is the note that the mark is still on (over_key; note: NULL: none): written before by itself it may be lost in a
// power cut that leaves what came after it. false: it has been called off, and nothing is written
static bool old_goes(Acc *a, Rec *r, const char *note, const char *mark) {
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
    jmap_db_hurry(true); // the window takes that lock as well: the disk is waited for after it (890)
    pthread_mutex_lock(&a->mu);
    bool back = !del->n_remove; // or has it been called off just now?
    for (int i = 0; i < a->incoming.n; i++) { const Op *x = a->incoming.v[i]->op; back |= x->type == OP_DESTROY && x->back && x->temp == o->temp; }
    if (!back) {
        jmap_db_together(jmap_ops_db(), true);
        jmap_db_put(jmap_ops_db(), key, b.p, b.n);
        jmap_db_del(jmap_ops_db(), mine);
        if (note) jmap_db_put(jmap_ops_db(), note, mark, strlen(mark));
        jmap_db_together(jmap_ops_db(), false);
        jmap_leaving_handed(a->id, r->key);
        vec_push(&a->moved, ((Moved){o->temp, o->from, d.key, xstrdup(b.p), r->key}));
    }
    pthread_mutex_unlock(&a->mu);
    jmap_db_hurry(false);
    jmap_db_commit(jmap_ops_db(), false);
    if (!back) jmap_post_send(jmap_post_new(a, jmap_run_moved));
    const int linger = atomic_load(&jmap_linger);
    if (linger) nanosleep(&(struct timespec){linger / 1000, linger % 1000 * 1000000l}, NULL);
    buf_free(&b);
    op_free(del);
    return !back;
}
static Net ends(Acc *a, const Strs *ids);
static Net arrived(Acc *a, Came *v, int n, const char *box) { // takes the ids
    Strs ids = {0};
    Net r = are_here(a, v, n, box);
    for (int i = 0; i < n; i++) {
        if (r == NET_OK && v[i].id) {
            jmap_ref_mark(a, "there", v[i].r->op->temp, v[i].theirs ? v[i].id : NULL); // NULL: an earlier run did not know better
            if (v[i].r->op->json) { Arena words = {0}; jmap_vouch_for(a, v[i].id, json_str(json_parse(&words, v[i].r->op->json, strlen(v[i].r->op->json)), "mid"), v[i].size, v[i].date); arena_free(&words); }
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
    // For certain, or a power cut could take it, and leave that the order is over, and the old one deleted. First under which name it is known here: what was done to it meanwhile calls it "#17", and would find nothing
    if (n == NET_OK && !(jmap_db_commit(jmap_ops_db(), true) && jmap_db_commit(a->store, true))) {
        for (int i = 0; i < a->ops.n; i++) if (a->ops.v[i]->op->type == OP_BRING && a->ops.v[i]->come && a->ops.v[i]->come->made && jmap_strs_has(ids, a->ops.v[i]->come->made)) a->ops.v[i]->again = time(NULL) + 10;
        return n;
    }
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
        char ref[16], mark[48];
        snprintf(ref, sizeof ref, "#%d", r->op->temp);
        mark_name(r, mark);
        const bool is = jmap_set_has(&a->known[T_EMAIL], r->come->made), ours = jmap_ref_marked(a, "ended", ref); // the second: an order of our own has deleted it or taken it further
        const bool marked_ = is && !a->no_marks && !jmap_ref_marked(a, "there", ref); // where the server has not kept it, taking it off does no harm. Also of one that was called off: it is to be deleted, but that may be refused, and then it stays (things_given_up)
        if (!r->op->copy && !r->op->back && r->come->at != GONE) {
            if (copied_still(r->op)) { r->again = time(NULL) + 2; continue; }
            if (!is && !ours) { i--; failed(a, r, tr("It got there, but cannot be found there any more.")); continue; } // the old one is the only one there is
        }
        char note[600], key[60];
        over_key(a, r->come->made, note);
        if (!(!r->op->copy && !r->op->back && r->come->at != GONE && old_goes(a, r, marked_ ? note : NULL, mark)) && marked_) {
            snprintf(key, sizeof key, "op/%d/%llu", a->id, (unsigned long long)r->key);
            jmap_db_together(jmap_ops_db(), true);
            jmap_db_put(jmap_ops_db(), note, mark, strlen(mark));
            jmap_db_del(jmap_ops_db(), key);
            jmap_db_together(jmap_ops_db(), false);
        }
        if (marked_) over_add(a, r->come->made, mark);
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
// Before it is on the wire the order is on the disk for certain: a power cut that took it would leave the letter in both for good, and nobody here would know why. A disk that does not take it: it goes later
static bool begun(Acc *a, Rec *const *v, int n) {
    if (jmap_db_commit(jmap_ops_db(), true)) return true;
    log_msg("bring: the disk does not take the order, so nothing goes yet");
    for (int i = 0; i < n; i++) if (v[i]) v[i]->tried = false, v[i]->again = time(NULL) + 30, jmap_rec_save(a, v[i]);
    return false;
}
static void lost(Acc *a, Rec *r, bool not_done) { if (not_done) r->tried = false; r->tried_at = time(NULL); jmap_rec_save(a, r); }
static bool says_no(const Json *res, const Json *bad, const char *error) { return res ? bad != NULL : error && !jmap_is_passing(error); } // else nobody knows whether it was done
static Net upload(Acc *a, Rec *r, char **blob, char why[ERR_TEXT]) { // NET_OK without a blob: all of them wait
    Net n = jmap_upload_bytes(a, a->line, r->come->data.p, r->come->data.n, "message/rfc822", NULL, NULL, blob, why);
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
    Order q;
    jmap_req_start(&q, a->ses);
    int at = jmap_order_open(&q, CAP_MAIL, "Email/import");
    jw_key(&q.w, "emails"); jw_obj(&q.w); jw_key(&q.w, "m"); jw_obj(&q.w);
    jw_kstr(&q.w, "blobId", blob);
    new_one(a, &q.w, r, box, json_parse(&arena, b->json, strlen(b->json)));
    jw_end_obj(&q.w); jw_end_obj(&q.w);
    jmap_req_close(&q);
    free(blob);
    const bool before = r->tried;
    begins(a, r);
    if (!begun(a, &r, 1)) { r->tried = before; jmap_req_free(&q); arena_free(&arena); return NET_OK; }
    n = jmap_order(a, &q);
    if (n != NET_OK) lost(a, r, q.not_done), memcpy(why, q.err, ERR_TEXT);
    else {
        const Json *res = jmap_req_result(&q, at, "Email/import"), *bad = json_path(res, "notCreated/m");
        const char *id = json_str(json_path(res, "created/m"), "id"), *type = res ? json_str(bad, "type") : jmap_req_error(&q, at), *has = json_str(bad, "existingId");
        if (id) c->id = xstrdup(id);
        else {
            lost(a, r, says_no(res, bad, type));
            jmap_set_error_text(bad, why);
            if (!res && jmap_req_error_text(&q, at)) snprintf(why, ERR_TEXT, tr("The server refused this: %.200s"), CLIP(jmap_req_error_text(&q, at), 200));
            bool passes = false;
            if (str_eq(type, "alreadyExists") && has) {
                if ((n = put_beside(a, has, box, &passes, why)) == NET_OK) c->id = xstrdup(has), c->theirs = true;
                else if (passes) n = later(a, r, n, why);
            } else if (!a->no_marks && (str_eq(type, "invalidProperties") || str_eq(type, "invalidArguments"))) a->no_marks = true, r->again = time(NULL) + 1; // it may not like the mark: once more without
            else if (n == NET_OK && a->parent && str_eq(type, "blobNotFound") && !atomic_load(&a->upload_own)) atomic_store(&a->upload_own, true); // once more, by way of our own account
            else if (n == NET_OK) n = !type || jmap_is_passing(type) || str_eq(type, "blobNotFound") || str_ifind(json_str(bad, "description"), "try again") ? later(a, r, NET_REFUSED, why) : NET_REFUSED;
        }
    }
    jmap_req_free(&q);
    arena_free(&arena);
    return n;
}
static void maybe_twice(Acc *a, const Json *meant) { const char *subject = json_str(meant, "subject"); jmap_maybe_twice(a, subject && *subject ? subject : tr("(no subject)")); }
void jmap_maybe_twice(Acc *a, const char *called) { // the move was taken back, and nobody can say any more whether it got through
    char text[ERR_TEXT];
    snprintf(text, sizeof text, tr("“%.200s” is back where it was. The server cannot say whether a copy of it was left here, so nothing was deleted here."), CLIP(called, 200));
    Post *p = jmap_post_new(a, jmap_run_said);
    p->a = arena_strndup(&p->arena, text, strlen(text));
    jmap_post_send(p);
}
static Net bring(Acc *a, Rec *r) { // one whose bytes are here; or it is gone where it was; or it was called off
    Bring *b = of(a, r);
    Arena arena = {0};
    char why[ERR_TEXT] = "", *box = NULL;
    const Json *meant = json_parse(&arena, r->op->json, strlen(r->op->json)), *there = b->json ? json_parse(&arena, b->json, strlen(b->json)) : NULL;
    const i64 size = json_int(meant, "size", 0);
    Came c = {.r = r};
    Net n = NET_OK;
    char ref_[16];
    jmap_refs_in(a, r);
    snprintf(ref_, sizeof ref_, "#%d", r->op->temp);
    if (r->tried && jmap_ref_marked(a, "ended", ref_)) { // it has come, and an order of ours has deleted it or taken it further since: a second one would be one too many
        arena_free(&arena);
        if (!r->op->copy && !r->op->back && b->at != GONE) {
            if (copied_still(r->op)) { r->again = time(NULL) + 2; return NET_OK; }
            old_goes(a, r, NULL, NULL);
        }
        jmap_rec_done(a, r);
        a->want |= 1u << T_BOX;
        return NET_OK;
    }
    if (r->op->back || b->at == GONE) { // the first: an earlier try may have got through. The second: this order was carried out before, and a power cut has brought it back
        const bool there_ = r->op->back && r->tried && b->at == LETTER;
        bool sure = false, ours = false;
        if (r->tried) n = marked(a, r, size, &c.id, &sure, why);
        c.theirs = !c.id; // whatever else is the same is not ours, or nobody can say whose it is: then it stays, whatever was taken back
        if (n == NET_OK && !c.id && !(there_ && sure) && (there_ || !r->op->back)) n = look(a, NULL, json_str(meant, "mid"), size, there_ ? &b->data : NULL, there_ ? &r->before : NULL, &c.id, NULL, r, &ours, why);
        c.theirs &= !ours;
        if (n == NET_OK && c.id && c.theirs && r->op->back) maybe_twice(a, meant);
        if (n == NET_REFUSED) n = later(a, r, n, why);
        else if (n == NET_OK && c.id) n = arrived(a, &(Came){r, c.id, c.theirs}, 1, NULL);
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
    if (n == NET_LATER) { a->box_busy = false; arena_free(&arena); if (later(a, r, NET_REFUSED, why) == NET_REFUSED) failed(a, r, why); return NET_OK; }
    if (n == NET_OK) {
        Strs like = {0};
        bool sure = false, ours = false;
        if (r->tried) n = marked(a, r, (i64)b->data.n, &c.id, &sure, why);
        c.theirs = !c.id;
        const bool found = c.id; // it may have gone on from there since, by an order of the run before
        if (n == NET_OK && !c.id) n = look(a, box, json_str(there, "mid"), (i64)b->data.n, &b->data, r->tried ? &r->before : NULL, &c.id, &like, r, &ours, why);
        c.theirs &= !ours;
        if (n == NET_REFUSED) n = later(a, r, n, why);
        else if (n == NET_OK && !c.id && !unsettled(r)) {
            if (!r->tried) jmap_strs_free(&r->before);
            for (int i = 0; i < like.n; i++) jmap_strs_add(&r->before, like.v[i]);
            c.theirs = false;
            n = import(a, r, box, &c, why);
        }
        jmap_strs_free(&like);
        bool undone = false; // it was taken back while this was asked
        pthread_mutex_lock(&a->mu);
        for (int i = 0; i < a->incoming.n; i++) undone |= a->incoming.v[i]->op->type == OP_DESTROY && a->incoming.v[i]->op->back && a->incoming.v[i]->op->temp == r->op->temp;
        pthread_mutex_unlock(&a->mu);
        if (n == NET_OK && c.id && c.theirs && r->tried && !sure && undone) maybe_twice(a, meant);
        if (n == NET_OK && c.id) n = arrived(a, &c, 1, found || ours ? NULL : box);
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
    for (int i = 0; i < n; i++) if (r == NET_REFUSED || (r == NET_LATER && later(a, v[i], NET_REFUSED, why) == NET_REFUSED)) failed(a, v[i], why);
    if (r == NET_LATER) a->box_busy = false, r = NET_REFUSED; // those wait, and nothing else does
    if (r != NET_OK) { free(box); return r == NET_REFUSED ? NET_OK : r; }
    Req g;
    Order q;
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
    for (int i = 0; i < n; i++) sized(&g, box, size_of(v[i]), a->ses->max_get, 0, "[\"id\",\"messageId\",\"size\"]");
    r = jmap_call(a, &g);
    const Json *there = bytes ? NULL : json_get(jmap_req_result(&g, c, "Email/get"), "list");
    const Json *src[64] = {0};
    bool any = false;
    for (int i = 0; i < n && r == NET_OK; i++) {
        const Json *page = json_get(jmap_req_result(&g, !bytes + 2 * i, "Email/query"), "ids"), *seen = jmap_req_result(&g, 1 + !bytes + 2 * i, "Email/get"), *like = page && page->len < MIN(PAGE, a->ses->max_get) ? json_get(seen, "list") : NULL, *meant = json_parse(&arena, v[i]->op->json, strlen(v[i]->op->json));
        for (const Json *e = there ? there->child : NULL; e && !src[i]; e = e->next) if (str_eq(json_str(e, "id"), v[i]->come->jid) && the_one(e, meant, true)) src[i] = e;
        if (bytes) src[i] = json_parse(&arena, v[i]->come->json, strlen(v[i]->come->json));
        if (!like || (!bytes && src[i] && !json_str(src[i], "blobId"))) src[i] = NULL; // nobody knows whether it is here, or there are more of them than one page has
        const char *mid = !src[i] ? NULL : bytes ? json_str(src[i], "mid") : mid_of(src[i]);
        for (const Json *e = like ? like->child : NULL; e && src[i]; e = e->next)
            if (jmap_as_long(json_int(e, "size", 0), json_int(meant, "size", 0)) && (!mid_of(e) || !mid || str_eq(mid_of(e), mid))) src[i] = NULL; // one that looks like it: only the bytes tell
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
        c = jmap_order_open(&q, CAP_MAIL, method);
        if (!file) jw_kstr(&q.w, "fromAccountId", from);
        jw_key(&q.w, file ? "emails" : "create"); jw_obj(&q.w);
        for (int i = 0; i < n; i++) if (src[i]) {
            char name[12];
            snprintf(name, sizeof name, "m%d", i);
            jw_key(&q.w, name); jw_obj(&q.w);
            if (file) jw_kstr(&q.w, "blobId", bytes ? blob[i] : json_str(src[i], "blobId")); else jw_kstr(&q.w, "id", v[i]->come->jid);
            new_one(a, &q.w, v[i], box, src[i]);
            jw_end_obj(&q.w);
            begins(a, v[i]);
        }
        jw_end_obj(&q.w);
        jmap_req_close(&q);
        Rec *go[64] = {0};
        for (int i = 0; i < n; i++) go[i] = src[i] ? v[i] : NULL;
        if (!begun(a, go, n)) { jmap_req_free(&q); for (int i = 0; i < n; i++) free(blob[i]); jmap_req_free(&g); free(box); arena_free(&arena); return NET_OK; }
        r = jmap_order(a, &q);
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
            if (!says_no(res, bad, error)) { if (later(a, v[i], NET_REFUSED, method) == NET_REFUSED) failed(a, v[i], tr("The server gave no answer to this.")); continue; }
            if (str_eq(type, "alreadyExists") && has) { bool passes = false; if ((r = put_beside(a, has, box, &passes, why)) == NET_OK) { all[i].id = xstrdup(has), all[i].theirs = true; continue; } if (r != NET_REFUSED) break; r = NET_OK; if (passes) { if (later(a, v[i], NET_REFUSED, why) == NET_REFUSED) failed(a, v[i], why); continue; } }
            if (!type || str_eq(type, "notFound") || str_eq(type, "alreadyExists") || str_eq(type, "blobNotFound") || str_eq(type, "invalidProperties")) { if (file) by_itself(v[i]); else a->no_copy = true; continue; } // also where the server knows no Email/copy, or not between these two
            jmap_set_error_text(bad, why);
            if (!(jmap_is_passing(type) || str_ifind(json_str(bad, "description"), "try again")) || later(a, v[i], NET_REFUSED, why) == NET_REFUSED) failed(a, v[i], why);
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
            if (r->op->type != OP_BRING || r->again > t || (any && held_back(a, r)) || (a->blind && jmap_blind_holds(a, r)) || (r->unsaid && r->aside > now_s())) continue; // the last: nobody says just now what its mailbox is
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
        if (one && one->come->made) { Strs ids = {0}; char ref_[16]; snprintf(ref_, sizeof ref_, "#%d", one->op->temp); jmap_post_made(a, jmap_ref_marked(a, "there", ref_) ? "LetterThere" : "Letter", one->op->temp, one->come->made); jmap_strs_add(&ids, one->come->made); n = ends(a, &ids); jmap_strs_free(&ids); }
        else if (one) n = bring(a, one);
        else if (k) n = bring_some(a, go, k);
        jmap_db_commit(a->store, false);
        pthread_mutex_lock(&a->mu);
        on &= !a->incoming.n && now_s() < until; // what the person does meanwhile comes first
        pthread_mutex_unlock(&a->mu);
    }
    return n;
}
