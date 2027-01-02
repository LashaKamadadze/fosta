// A small mail server with two people, me and other, for letters that go from one account into another (test_jmap.c, across). What the large one in
// test_jmap.c does wrong it does too, but only where it is told to
typedef struct { int id, n, changed, born; char box; bool star, gone; char mark[48]; int named; } PairMail; // named: it bears the Message-ID of this one (0: its own). n: which letter it is; box: 'i', 'e' or 't'; mark: a keyword of ours on it
static struct {
    pthread_mutex_t mu;
    bool down;                 // nobody there
    const char *busy; int who; // this person hears "serverUnavailable" to that method, about letter busy_n (0: about any)
    int busy_n, busy_said;
    const char *lie; int how, lies; // so many answers to this method are none, and it does nothing: see LIES
    bool forgets;              // it cannot say what has changed since a state
    bool ignores;              // it takes "ifInState" and does not look at it, as James 3.9 and TMail 1.0
    bool tardy, go; char *lost; // the line breaks at the next star; go: and now that is carried out after all
    bool keeps;                // it deletes no letter, and says that this is forbidden
    int mute_set;              // 1 or 2: no Email/set of the first or the second person gets through, and all else does
    bool between; char *import; // the line breaks at the next Email/import, and that is carried out just after it was asked for by our mark
    bool drops, strict;        // it says nothing, and does not keep a keyword that it does not know; it refuses one
    bool one_only;             // no second letter that is the same: "alreadyExists"
    const char *mute; int mutes; // this method is done, and nobody hears a word of it
    void (*at_set)(void); int at_who; bool at_move; // once, at the next Email/set of this person, under mu. at_move: that puts something elsewhere
    const char *watch; int reads; // so often this letter of the first person was asked for
    int odd;                   // this letter has no Message-ID, and is four bytes longer with the second person
    int vanish;                // this letter is deleted by another program as soon as it has been seen here
    int refuses;               // so often it refuses to put a letter elsewhere, for good: the whole method, and not a word about the letter
    char box[400]; int boxes, box_state; // so many mailboxes were made: "New", or one with a role
    bool full[2], hold, held;  // hold: the answer with the whole letter waits, and is lost then
    struct { PairMail v[600]; int n, state, made; } of[2];
} P = {.mu = PTHREAD_MUTEX_INITIALIZER};
#define PAIR(x) ({ pthread_mutex_lock(&P.mu); typeof(x) v_ = (x); pthread_mutex_unlock(&P.mu); v_; })
static void pair_text(int n, char out[300]) { snprintf(out, 300, "From: Nino <nino@x.ge>\r\nTo: me@x.ge\r\nSubject: Letter %d\r\nMessage-ID: <n%d@x.ge>\r\nDate: Tue, 05 Mar 2024 06:07:08 +0000\r\n\r\nWords of letter %d.\r\n", n, n, n); }
static PairMail *pair_put(int who, int n, char box) { // under mu
    PairMail *m = &P.of[who].v[P.of[who].n++];
    *m = (PairMail){.id = P.of[who].n, .n = n, .box = box, .changed = P.of[who].state + 1, .born = P.of[who].state + 1};
    P.of[who].state++;
    P.of[who].made = P.of[who].n;
    return m;
}
static PairMail *pair_find(int who, const char *id) { for (int i = 0; id && i < P.of[who].n; i++) if (!P.of[who].v[i].gone && atoi(id + 1) == P.of[who].v[i].id) return &P.of[who].v[i]; return NULL; }
static int pair_has(int who, int n, char box) { int k = 0; pthread_mutex_lock(&P.mu); for (int i = 0; i < P.of[who].n; i++) k += !P.of[who].v[i].gone && P.of[who].v[i].n == n && (!box || P.of[who].v[i].box == box); pthread_mutex_unlock(&P.mu); return k; }
static bool pair_star(int who, int n) { bool is = false; pthread_mutex_lock(&P.mu); for (int i = 0; i < P.of[who].n; i++) is |= !P.of[who].v[i].gone && P.of[who].v[i].n == n && P.of[who].v[i].star; pthread_mutex_unlock(&P.mu); return is; }
static bool pair_told(int who, const PairMail *m, const char *id) { return P.busy && who == P.who && (!P.busy_n || (m ? m->n == P.busy_n : id == NULL)); }
static i64 pair_size(int who, int n) { char text[300]; pair_text(n, text); return (i64)strlen(text) + (who && n == P.odd ? 4 : 0); }
static void pair_mail(JW *w, int who, const PairMail *m) {
    char text[300], id[20];
    pair_text(m->n, text);
    snprintf(id, sizeof id, "p%d", m->id);
    jw_obj(w);
    jw_kstr(w, "id", id); jw_kstr(w, "blobId", id); jw_kstr(w, "threadId", id);
    jw_key(w, "mailboxIds"); jw_obj(w); jw_kbool(w, (char[]){m->box, 0}, true); jw_end_obj(w);
    jw_key(w, "keywords"); jw_obj(w); if (m->star) jw_kbool(w, "$flagged", true); if (*m->mark) jw_kbool(w, m->mark, true); jw_end_obj(w);
    jw_kint(w, "size", pair_size(who, m->n)); jw_kstr(w, "receivedAt", "2024-03-05T06:07:08Z");
    snprintf(id, sizeof id, "n%d@x.ge", m->named ? m->named : m->n);
    jw_key(w, "messageId"); if (m->n == P.odd) jw_null(w); else { jw_arr(w); jw_str(w, id); jw_end_arr(w); }
    snprintf(id, sizeof id, "Letter %d", m->n);
    jw_kstr(w, "subject", id); jw_kstr(w, "sentAt", "2024-03-05T06:07:08Z"); jw_kstr(w, "preview", "Words");
    jw_key(w, "from"); jw_raw(w, "[{\"name\":\"Nino\",\"email\":\"nino@x.ge\"}]"); jw_key(w, "to"); jw_raw(w, "[{\"name\":null,\"email\":\"me@x.ge\"}]");
    jw_kbool(w, "hasAttachment", false);
    jw_end_obj(w);
}
static void pair_method(JW *w, int who, const char *name, const Json *args, const Json *done) {
    char state[20];
    const Json *ids = json_get(args, "ids"), *ref = json_get(args, "#ids");
    for (const Json *d = ref && done ? done->child : NULL; d; d = d->next) if (str_eq(json_at(d, 2)->str, json_str(ref, "resultOf"))) ids = json_get(json_at(d, 1), json_str(ref, "path") + 1);
    snprintf(state, sizeof state, "s%d", P.of[who].state);
    jw_kstr(w, "accountId", who ? "Q" : "A");
    if (str_eq(name, "Mailbox/set")) {
        const Json *b = json_path(args, "create/b");
        const bool archive = b && json_str(b, "role");
        char more[160];
        P.box_state++, P.boxes += b != NULL;
        jw_key(w, "created"); jw_raw(w, !b ? "{}" : archive ? "{\"b\":{\"id\":\"m\"}}" : "{\"b\":{\"id\":\"n\"}}");
        snprintf(more, sizeof more, ",{\"id\":\"%s\",\"name\":\"%.40s\",\"role\":%s}", archive ? "m" : "n", b ? json_str(b, "name") : "", archive ? "\"archive\"" : "null");
        if (b) strncat(P.box, more, sizeof P.box - strlen(P.box) - 1);
    } else if (str_eq(name, "Mailbox/get")) {
        snprintf(state, sizeof state, "b%d", P.box_state);
        jw_kstr(w, "state", state); jw_key(w, "notFound"); jw_raw(w, "[]"); jw_key(w, "list");
        char list[700];
        snprintf(list, sizeof list, "[{\"id\":\"i\",\"name\":\"Inbox\",\"role\":\"inbox\"},{\"id\":\"e\",\"name\":\"Shelf\",\"role\":null},{\"id\":\"t\",\"name\":\"Trash\",\"role\":\"trash\"}%s]", who ? "" : P.box);
        Arena a = {0};
        const Json *all = json_parse(&a, list, strlen(list));
        jw_arr(w);
        for (const Json *b = all->child; b; b = b->next) {
            bool wanted = !ids || ids->type != J_ARR;
            for (const Json *x = !wanted ? ids->child : NULL; x; x = x->next) wanted |= str_eq(x->str, json_str(b, "id"));
            Buf one = {0};
            json_write(b, &one);
            if (wanted) jw_raw(w, one.p);
            buf_free(&one);
        }
        jw_end_arr(w);
        arena_free(&a);
    } else if (str_eq(name, "Identity/get")) {
        jw_kstr(w, "state", "b"); jw_key(w, "notFound"); jw_raw(w, "[]"); jw_key(w, "list");
        jw_raw(w, "[{\"id\":\"I\",\"name\":\"Me\",\"email\":\"me@x.ge\"}]");
    } else if (str_eq(name, "EmailSubmission/query")) {
        jw_kstr(w, "queryState", "n"); jw_key(w, "ids"); jw_raw(w, "[]");
    } else if (str_eq(name, "EmailSubmission/get") || str_eq(name, "Thread/get")) {
        jw_kstr(w, "state", "n"); jw_key(w, "list"); jw_raw(w, "[]"); jw_key(w, "notFound"); jw_raw(w, "[]");
    } else if (str_eq(name, "Email/query")) {
        const Json *f = json_get(args, "filter");
        const char *box = json_str(f, "inMailbox");
        int all = 0;
        const int from = (int)json_int(args, "position", 0), to = from + (int)json_int(args, "limit", 1000);
        jw_kstr(w, "queryState", state); jw_kbool(w, "canCalculateChanges", false); jw_kint(w, "position", from); jw_key(w, "ids"); jw_arr(w);
        for (int i = 0; i < P.of[who].n; i++) {
            const PairMail *m = &P.of[who].v[i];
            char id[20];
            const i64 size = pair_size(who, m->n);
            if (m->gone || (box && *box != m->box) || size < json_int(f, "minSize", 0) || size >= json_int(f, "maxSize", 1 << 30) || json_get(f, "header") || (json_get(f, "hasKeyword") && !str_eq(json_str(f, "hasKeyword"), m->mark))) continue;
            snprintf(id, sizeof id, "p%d", m->id);
            if (all >= from && all < to) jw_str(w, id);
            all++;
        }
        jw_end_arr(w); jw_kint(w, "total", all);
    } else if (str_eq(name, "Email/get")) {
        jw_kstr(w, "state", state); jw_key(w, "list"); jw_arr(w);
        for (const Json *x = ids ? ids->child : NULL; x; x = x->next) if (pair_find(who, x->str)) pair_mail(w, who, pair_find(who, x->str));
        jw_end_arr(w); jw_key(w, "notFound"); jw_arr(w);
        for (const Json *x = ids ? ids->child : NULL; x; x = x->next) if (!pair_find(who, x->str)) jw_str(w, x->str);
        jw_end_arr(w);
    } else if (str_eq(name, "Email/changes")) {
        const int since = atoi(json_str(args, "sinceState") + 1);
        jw_kstr(w, "oldState", json_str(args, "sinceState")); jw_kstr(w, "newState", state); jw_kbool(w, "hasMoreChanges", false);
        static const char *const LIST[] = {"created", "updated", "destroyed"};
        for (int k = 0; k < 3; k++) {
            jw_key(w, LIST[k]); jw_arr(w);
            for (int i = 0; i < P.of[who].n; i++) { const PairMail *m = &P.of[who].v[i]; char id[20]; snprintf(id, sizeof id, "p%d", m->id); if (m->changed > since && (k == 2 ? m->gone : !m->gone && k == (m->born <= since))) jw_str(w, id); }
            jw_end_arr(w);
        }
    } else if (str_eq(name, "Email/set")) {
        Buf bad_ = {0};
        jw_kstr(w, "oldState", state);
        jw_key(w, "updated"); jw_obj(w);
        const Json *up = json_get(args, "update"), *off = json_get(args, "destroy");
        for (const Json *x = up && up->type == J_OBJ ? up->child : NULL; x; x = x->next) {
            PairMail *m = pair_find(who, x->key);
            const Json *in = json_get(x, "mailboxIds");
            if (!m) { buf_fmt(&bad_, "%s\"%s\":{\"type\":\"notFound\"}", bad_.n ? "," : "", x->key); continue; }
            if (in && in->child) m->box = *in->child->key;
            for (const Json *p = x->child; p; p = p->next) {
                if (str_eq(p->key, "keywords/$flagged")) m->star = p->type == J_BOOL;
                if (str_starts(p->key, "mailboxIds/") && p->type == J_BOOL) m->box = p->key[11];
                if (*m->mark && str_starts(p->key, "keywords/") && str_eq(p->key + 9, m->mark) && p->type != J_BOOL) *m->mark = 0;
            }
            m->changed = ++P.of[who].state;
            jw_key(w, x->key); jw_null(w);
        }
        jw_end_obj(w); jw_key(w, "destroyed"); jw_arr(w);
        for (const Json *x = off && off->type == J_ARR ? off->child : NULL; x; x = x->next) { PairMail *m = pair_find(who, x->str); if (m && !P.keeps) m->gone = true, m->changed = ++P.of[who].state, jw_str(w, x->str); }
        jw_end_arr(w);
        if (P.keeps && off && off->child) { jw_key(w, "notDestroyed"); jw_obj(w); for (const Json *x = off->child; x; x = x->next) jw_key(w, x->str), jw_raw(w, "{\"type\":\"forbidden\"}"); jw_end_obj(w); }
        if (bad_.n) { char *all = NULL; if (asprintf(&all, "{%s}", bad_.p) > 0) jw_key(w, "notUpdated"), jw_raw(w, all); free(all); }
        snprintf(state, sizeof state, "s%d", P.of[who].state);
        jw_kstr(w, "newState", state);
        buf_free(&bad_);
    } else if (str_eq(name, "Email/import")) {
        const Json *e = json_get(args, "emails");
        const PairMail *has = NULL;
        const char *word = NULL;
        for (const Json *x = e ? e->child : NULL; x; x = x->next) { // one answer to all of them: the tests send such letters alone
            const Json *kw = json_get(x, "keywords");
            for (int i = 0; P.one_only && i < P.of[who].n; i++) if (!P.of[who].v[i].gone && P.of[who].v[i].n == atoi(json_str(x, "blobId") + 2)) has = &P.of[who].v[i];
            for (const Json *k = kw ? kw->child : NULL; k; k = k->next) if (str_starts(k->key, "$fosta-came-")) word = k->key;
        }
        const char *const no = P.full[who] ? "overQuota" : has ? "alreadyExists" : P.strict && word ? "invalidProperties" : NULL;
        jw_key(w, no ? "notCreated" : "created"); jw_obj(w);
        for (const Json *x = e ? e->child : NULL; x; x = x->next) {
            jw_key(w, x->key); jw_obj(w);
            if (no) {
                char id[20];
                jw_kstr(w, "type", no);
                if (has) snprintf(id, sizeof id, "p%d", has->id), jw_kstr(w, "existingId", id);
            } else {
                const Json *in = json_get(x, "mailboxIds");
                PairMail *m = pair_put(who, atoi(json_str(x, "blobId") + 2), in && in->child ? *in->child->key : 'i'); // "up7"
                char id[20];
                m->star = json_bool(json_get(x, "keywords"), "$flagged", false);
                for (const Json *k = json_get(x, "keywords") ? json_get(x, "keywords")->child : NULL; k && !P.drops; k = k->next) if (str_starts(k->key, "$fosta-came-")) snprintf(m->mark, sizeof m->mark, "%s", k->key);
                snprintf(id, sizeof id, "p%d", m->id);
                jw_kstr(w, "id", id);
            }
            jw_end_obj(w);
        }
        jw_end_obj(w);
    }
}
static const char *const LIES[] = {"false", "[]", "{\"accountId\":\"somebody\",\"updated\":{\"%s\":null},\"created\":{\"m0\":{\"id\":\"p1\"},\"m\":{\"id\":\"p1\"}}}", "{\"updated\":false,\"created\":false}", "{\"updated\":{},\"created\":{},\"destroyed\":[]}", "{}",
    "{\"updated\":{\"p999\":null},\"created\":{\"m0\":null,\"m\":null}}", "{\"updated\":[\"%s\"],\"created\":[\"p1\"]}", "{\"notUpdated\":\"no\",\"notCreated\":\"no\",\"updated\":{\"%s\":null},\"created\":{\"m0\":{\"id\":7},\"m\":{\"id\":7}}}"};
static bool pair_do(HttpClient *c, const HttpReq *q, HttpRes *r) {
    int who = 0;
    for (const char *const *h = q->headers; h && *h; h++) if (str_eq(*h, "Authorization: Basic b3RoZXI6cHc=")) who = 1; // other:pw
    if (q->on_data) { snprintf(r->err, ERR_TEXT, "No push here."); return false; }
    if (PAIR(P.down)) { c->number = 0; snprintf(r->err, ERR_TEXT, "Nobody there."); r->unsent = true; return false; }
    if (q->over && c->number != q->over) { snprintf(r->err, ERR_TEXT, "Stranger."); r->unsent = r->stranger = true; return false; } // the real one sends nothing then
    static _Atomic u64 numbers = 1u << 20;
    if (!c->number) c->number = atomic_fetch_add(&numbers, 1), atomic_store(&c->line, LOCKED(S.lines));
    r->over = c->number;
    pthread_mutex_lock(&P.mu);
    char *again = NULL;
    const bool breaks = !who && P.tardy && q->body && memmem(q->body, q->body_n, "keywords/$flagged\":true", 23);
    if (breaks) P.tardy = false, P.lost = xstrndup(q->body, q->body_n); else if (!who && P.go) again = P.lost, P.lost = NULL, P.go = false;
    pthread_mutex_unlock(&P.mu);
    pthread_mutex_lock(&P.mu);
    const bool unheard = P.mute_set == who + 1 && q->body && memmem(q->body, q->body_n, "\"Email/set\"", 11), cut = who && P.between && q->body && memmem(q->body, q->body_n, "Email/import", 12);
    if (cut) P.between = false, P.import = xstrndup(q->body, q->body_n);
    pthread_mutex_unlock(&P.mu);
    if (breaks || cut || unheard) { c->number = 0, r->over = 0; snprintf(r->err, ERR_TEXT, "The line is gone."); return false; }
    if (again) {
        HttpReq late = *q;
        HttpRes none = {0};
        late.body = again, late.body_n = strlen(again), late.url = "https://pair.x.ge/api";
        pair_do(c, &late, &none);
        buf_free(&none.body); free(again);
    }
    bool whole = q->body && memmem(q->body, q->body_n, "threadId", 8) && !memmem(q->body, q->body_n, "Email/changes", 13); // a letter as our own store wants it
    r->status = 200;
    pthread_mutex_lock(&P.mu);
    P.reads += !who && P.watch && q->body && memmem(q->body, q->body_n, "Email/get", 9) && memmem(q->body, q->body_n, P.watch, strlen(P.watch));
    if (str_ends(q->url, "/session")) {
        buf_fmt(&r->body, "{\"capabilities\":{\"urn:ietf:params:jmap:core\":{\"maxCallsInRequest\":16,\"maxObjectsInGet\":100,\"maxObjectsInSet\":100},\"urn:ietf:params:jmap:mail\":{},\"urn:ietf:params:jmap:submission\":{}},"
            "\"accounts\":{\"%c\":{\"isPersonal\":true,\"accountCapabilities\":{}}},\"primaryAccounts\":{\"urn:ietf:params:jmap:core\":\"%c\",\"urn:ietf:params:jmap:mail\":\"%c\",\"urn:ietf:params:jmap:submission\":\"%c\"},"
            "\"apiUrl\":\"https://pair.x.ge/api\",\"uploadUrl\":\"https://pair.x.ge/upload/{accountId}\",\"downloadUrl\":\"https://pair.x.ge/download/{accountId}/{blobId}\",\"state\":\"q\"}", "AQ"[who], "AQ"[who], "AQ"[who], "AQ"[who]);
    } else if (strstr(q->url, "/upload/")) {
        const char *at = memmem(q->body, q->body_n, "Letter ", 7);
        r->status = 201;
        buf_fmt(&r->body, "{\"blobId\":\"up%d\",\"size\":%zu}", at ? atoi(at + 7) : 0, q->body_n);
    } else if (strstr(q->url, "/download/")) {
        const PairMail *m = pair_find(who, strrchr(q->url, '/') + 1);
        char text[300];
        if (m) pair_text(m->n, text), buf_str(&r->body, text); else r->status = 404;
    } else {
        Arena a = {0};
        const Json *calls = json_get(json_parse(&a, q->body, q->body_n), "methodCalls");
        JW w = {0};
        jw_arr(&w);
        for (const Json *x = calls ? calls->child : NULL; x; x = x->next) {
            const char *name = json_at(x, 0)->str;
            const Json *args = json_at(x, 1), *up = json_get(args, "update");
            Buf so_far = {0};
            buf_str(&so_far, w.b.p); buf_ch(&so_far, ']');
            const Json *done = json_parse(&a, so_far.p, so_far.n);
            buf_free(&so_far);
            bool about = false, moves = false;
            for (const Json *u = up && up->type == J_OBJ ? up->child : NULL; u; u = u->next) about |= pair_told(who, pair_find(who, u->key), u->key), moves |= json_get(u, "mailboxIds") != NULL;
            const bool never = (moves && P.refuses > 0 && P.refuses--) || (P.forgets && str_eq(name, "Email/changes"));
            const bool busy = str_eq(P.busy, name) && (P.busy_n ? about : who == P.who);
            P.busy_said += busy;
            if (who == P.at_who && P.at_set && str_eq(name, "Email/set") && (moves || !P.at_move)) P.at_set(), P.at_set = NULL, P.at_move = false;
            if (P.lies > 0 && str_eq(P.lie, name)) {
                char say[400];
                P.lies--;
                snprintf(say, sizeof say, LIES[P.how], up && up->child ? up->child->key : "");
                jw_arr(&w); jw_str(&w, name); jw_raw(&w, say); jw_str(&w, json_at(x, 2)->str); jw_end_arr(&w);
                continue;
            }
            char now[20];
            snprintf(now, sizeof now, "s%d", P.of[who].state);
            const bool other = !P.ignores && str_eq(name, "Email/set") && json_str(args, "ifInState") && !str_eq(json_str(args, "ifInState"), now);
            if (P.mutes > 0 && str_eq(P.mute, name)) {
                JW none = {0};
                P.mutes--;
                jw_obj(&none); pair_method(&none, who, name, args, done); buf_free(&none.b);
                jw_arr(&w); jw_str(&w, name); jw_raw(&w, "{}"); jw_str(&w, json_at(x, 2)->str); jw_end_arr(&w);
                continue;
            }
            jw_arr(&w);
            jw_str(&w, busy || never || other ? "error" : name); jw_obj(&w);
            if (busy || never || other) jw_kstr(&w, "type", busy ? "serverUnavailable" : other ? "stateMismatch" : P.forgets ? "cannotCalculateChanges" : "invalidArguments"); else pair_method(&w, who, name, args, done);
            jw_end_obj(&w); jw_str(&w, json_at(x, 2)->str); jw_end_arr(&w);
        }
        jw_end_arr(&w);
        buf_fmt(&r->body, "{\"sessionState\":\"q\",\"methodResponses\":%s}", w.b.p);
        buf_free(&w.b);
        arena_free(&a);
    }
    for (int i = 0; who == 1 && P.vanish && !whole && q->body && memmem(q->body, q->body_n, "\"mailboxIds\",\"size\",\"keywords\"", 30) && i < P.of[1].n; i++) { PairMail *m = &P.of[1].v[i]; if (m->n == P.vanish && !m->gone) m->gone = true, m->changed = ++P.of[1].state; }
    char *now = who && P.import && q->body && memmem(q->body, q->body_n, "hasKeyword", 10) ? P.import : NULL;
    if (now) P.import = NULL;
    const bool holds = P.hold && whole && who == 1;
    P.held |= holds;
    pthread_mutex_unlock(&P.mu);
    if (now) {
        HttpReq late = *q;
        HttpRes none = {0};
        late.body = now, late.body_n = strlen(now), late.url = "https://pair.x.ge/api";
        pair_do(c, &late, &none);
        buf_free(&none.body); free(now);
    }
    if (!holds) return true;
    while (PAIR(P.hold) && !atomic_load(&c->stop)) usleep(2000);
    buf_free(&r->body);
    r->status = 0;
    snprintf(r->err, ERR_TEXT, "The line is gone.");
    return false;
}
