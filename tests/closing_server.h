// Two small mail servers behind one address, for test_jmap.c (closing). In front stands one of them, and at a word the other one, which gives the same names to other things. They keep anything by its
// type: letters, mailboxes, events, cards. Each kind has a state of its own, as Stalwart has it. They can close the connection after every answer, and then only what is said in one request
// belongs together
typedef struct { char type[20], id[24]; char *json; bool dead; int made, changed; } CThing;
typedef struct { CThing t[300]; int n, count; } CStore;
static struct {
    bool on, silent, closes, alike; int skip; // alike: both give the same states, and only the session is another; skip: so many of what swap_look waits for come before it
                           // closes: each connection, behind its answer
    CStore s[2]; int front; // who answers
    const char *ignores;   // the kinds for which it takes ifInState and does the order all the same: "Email EmailSubmission"
    const char *swap_at;   // just when a request with this in it arrives, the other one stands there
    const char *swap_look; // the same with a question
    bool down;
    int breaks;            // so often the connection that was looked at is gone when an order or a file is to go over it
    int done_there;        // orders that the other one has carried out
    int requests, orders, asked_without, uploads, words, probes, refused; // asked_without: orders without ifInState that do not hang on one before them; refused: stateMismatch
    int ids;
    char given[2][600];    // whom letters went to, from each: "address subject;"
    u64 conn;
} C;
static CThing *c_find(CStore *s, const char *type, const char *id) { for (int i = 0; id && i < s->n; i++) if (!s->t[i].dead && str_eq(s->t[i].type, type) && str_eq(s->t[i].id, id)) return &s->t[i]; return NULL; }
static CThing *c_put(CStore *s, const char *type, const char *id, const char *json) {
    CThing *t = c_find(s, type, id);
    if (!t) { t = &s->t[s->n++]; *t = (CThing){.made = s->count + 1}; snprintf(t->type, sizeof t->type, "%s", type); snprintf(t->id, sizeof t->id, "%s", id); }
    char *new_ = xstrdup(json);
    free(t->json);
    t->json = new_;
    t->changed = ++s->count;
    return t;
}
static int c_state(const CStore *s, const char *type) { int n = 0; for (int i = 0; i < s->n; i++) if (str_eq(s->t[i].type, type)) n = MAX(n, s->t[i].changed); return n; }
static void c_state_text(const CStore *s, const char *type, char out[24]) { if (C.alike) snprintf(out, 24, "77"); else snprintf(out, 24, "%d", (s == &C.s[1] ? 5000 : 1000) + c_state(s, type)); }
static const Json *c_arg(const Json *args, const Json *done, const char *key) { // "#ids" too
    char ref[24];
    snprintf(ref, sizeof ref, "#%s", key);
    const Json *r = json_get(args, ref);
    if (!r) return json_get(args, key);
    for (const Json *d = done ? done->child : NULL; d; d = d->next) if (str_eq(json_at(d, 2)->str, json_str(r, "resultOf")) && str_eq(json_at(d, 0)->str, json_str(r, "name"))) return json_path(json_at(d, 1), json_str(r, "path") + 1);
    return NULL;
}
static bool c_matches(const CThing *t, const Json *f) { // of Email/query
    Arena a = {0};
    const Json *j = json_parse(&a, t->json, strlen(t->json));
    bool is = true;
    for (const Json *c = json_get(f, "conditions") ? json_get(f, "conditions")->child : NULL; c; c = c->next) is &= c_matches(t, c);
    if (json_str(f, "inMailbox")) is &= json_get(json_get(j, "mailboxIds"), json_str(f, "inMailbox")) != NULL;
    if (json_get(f, "minSize")) is &= json_int(j, "size", 0) >= json_int(f, "minSize", 0);
    if (json_get(f, "maxSize")) is &= json_int(j, "size", 0) < json_int(f, "maxSize", 0);
    if (json_get(f, "header")) { const Json *v = json_at(json_get(f, "header"), 1), *m_ = json_path(j, "messageId/0"); is &= v && m_ && strstr(v->str, m_->str); }
    if (json_str(f, "text")) is &= strstr(t->json, json_str(f, "text")) != NULL;
    arena_free(&a);
    return is;
}
static bool c_ignores(const char *type) { for (const char *p = C.ignores; p && (p = strstr(p, type)); p++) if ((p == C.ignores || p[-1] == ' ') && (!p[strlen(type)] || p[strlen(type)] == ' ')) return true; return false; }
static void c_call(const char *name, const Json *args, const Json *done, const char *cid, char made_as[40][2][24], int *n_made, JW *w, Arena *arena) {
    CStore *s = &C.s[C.front];
    char type[24], st[24];
    const char *verb = strchr(name, '/') + 1, *answer = name;
    JW o = {0};
    Buf more = {0}; // an answer behind this one
    snprintf(type, sizeof type, "%.*s", (int)(verb - 1 - name), name);
    c_state_text(s, type, st);
    jw_obj(&o);
    const bool sets = str_eq(verb, "set"), imports = str_eq(verb, "import");
    const char *in = json_str(args, "ifInState");
    const bool probe = json_path(args, "update/z9z9z9z9z9z9") || (json_get(args, "emails") && !json_get(args, "emails")->child); // it only asks whether the condition is heeded
    C.probes += probe;
    if (str_eq(name, "Core/echo")) {}
    else if ((sets || imports) && in && !str_eq(in, st) && !c_ignores(type)) { C.refused += !probe; answer = "error"; jw_kstr(&o, "type", "stateMismatch"); }
    else if (str_eq(verb, "get")) {
        const Json *ids = c_arg(args, done, "ids");
        jw_kstr(&o, "accountId", json_str(args, "accountId")); jw_kstr(&o, "state", st);
        jw_key(&o, "list"); jw_arr(&o);
        for (int i = 0; i < s->n; i++) {
            bool wanted = !s->t[i].dead && str_eq(s->t[i].type, str_eq(type, "Thread") ? "Email" : type), named = !ids || ids->type != J_ARR;
            for (const Json *x = named ? NULL : ids->child; x; x = x->next) named |= str_eq(x->str, s->t[i].id);
            if (!wanted || !named) continue;
            Buf b = {0};
            if (str_eq(type, "Thread")) buf_fmt(&b, "{\"id\":\"%s\",\"emailIds\":[\"%s\"]}", s->t[i].id, s->t[i].id); else buf_fmt(&b, "{\"id\":\"%s\",%s", s->t[i].id, s->t[i].json + 1);
            const Json *it = str_eq(type, "Email") && json_path(args, "properties/4") && str_eq(json_path(args, "properties/4")->str, "bodyValues") ? json_parse(arena, b.p, b.n) : NULL;
            if (json_get(it, "bodyStructure")) { // a letter is read back: its words and its files, as they were understood
                Buf out[3] = {0};
                int k = 0;
                parts_of(json_get(it, "bodyStructure"), json_get(it, "bodyValues"), out, &k);
                b.p[--b.n] = 0;
                for (k = 0; k < 3; k++) buf_fmt(&b, ",\"%s\":[%s]", (const char *[]){"textBody", "htmlBody", "attachments"}[k], out[k].p ? out[k].p : ""), buf_free(&out[k]);
                buf_ch(&b, '}');
            }
            jw_raw(&o, b.p);
            buf_free(&b);
        }
        jw_end_arr(&o);
        jw_key(&o, "notFound"); jw_arr(&o);
        for (const Json *x = ids && ids->type == J_ARR ? ids->child : NULL; x; x = x->next) if (!c_find(s, str_eq(type, "Thread") ? "Email" : type, x->str)) jw_str(&o, x->str);
        jw_end_arr(&o);
    } else if (str_eq(verb, "changes")) {
        const int since = atoi(json_str(args, "sinceState") ? json_str(args, "sinceState") : "0") - (s == &C.s[1] ? 5000 : 1000);
        if (since < 0 || since > s->count) { answer = "error"; jw_kstr(&o, "type", "cannotCalculateChanges"); }
        else {
            jw_kstr(&o, "accountId", json_str(args, "accountId")); jw_kstr(&o, "oldState", json_str(args, "sinceState")); jw_kstr(&o, "newState", st); jw_kbool(&o, "hasMoreChanges", false);
            for (int k = 0; k < 3; k++) {
                jw_key(&o, (const char *[]){"created", "updated", "destroyed"}[k]); jw_arr(&o);
                for (int i = 0; i < s->n; i++) if (str_eq(s->t[i].type, type) && s->t[i].changed > since && (k == 2 ? s->t[i].dead && s->t[i].made <= since : !s->t[i].dead && (k ? s->t[i].made <= since : s->t[i].made > since))) jw_str(&o, s->t[i].id);
                jw_end_arr(&o);
            }
        }
    } else if (str_eq(verb, "query")) {
        int n = 0;
        jw_kstr(&o, "accountId", json_str(args, "accountId")); jw_kstr(&o, "queryState", st);
        jw_key(&o, "ids"); jw_arr(&o);
        for (int i = s->n; i-- > 0;) if (!s->t[i].dead && str_eq(s->t[i].type, type) && (!str_eq(type, "Email") || c_matches(&s->t[i], json_get(args, "filter")))) if (n++ >= json_int(args, "position", 0)) jw_str(&o, s->t[i].id);
        jw_end_arr(&o);
        jw_kint(&o, "position", json_int(args, "position", 0)); jw_kint(&o, "total", n);
    } else if (sets || imports) {
        C.orders += !probe;
        jw_kstr(&o, "accountId", json_str(args, "accountId")); jw_kstr(&o, "oldState", st);
        JW yes = {0}, no = {0}, up = {0}, not_up = {0}, gone = {0}, stays = {0};
        jw_obj(&yes); jw_obj(&no); jw_obj(&up); jw_obj(&not_up); jw_arr(&gone); jw_obj(&stays);
        const Json *c = json_get(args, imports ? "emails" : "create"), *u = json_get(args, "update"), *d = c_arg(args, done, "destroy");
        bool tied = false;
        for (const Json *x = c ? c->child : NULL; x; x = x->next) {
            char id_[24];
            Arena own = {0};
            const char *of = json_str(x, "emailId"), *real = of;
            if (of && *of == '#') { tied = true, real = NULL; for (int i = 0; i < *n_made; i++) if (str_eq(made_as[i][0], of + 1)) real = made_as[i][1]; }
            if (str_eq(type, "EmailSubmission")) {
                CThing *letter = c_find(s, "Email", real);
                if (!letter) { jw_key(&no, x->key); jw_raw(&no, "{\"type\":\"invalidProperties\",\"description\":\"no such letter\"}"); continue; }
                const Json *to = json_path(x, "envelope/rcptTo/0"), *l = json_parse(&own, letter->json, strlen(letter->json));
                const bool later = json_path(x, "envelope/mailFrom/parameters/HOLDFOR");
                if (!later) snprintf(C.given[C.front] + strlen(C.given[C.front]), sizeof C.given[0] - strlen(C.given[0]), "%s %s;", json_str(to, "email"), json_str(l, "subject"));
                snprintf(id_, sizeof id_, "s%d", ++C.ids);
                char at[24], json[300];
                time_iso(at, time(NULL) + (later ? 7200 : 0));
                snprintf(json, sizeof json, "{\"emailId\":\"%s\",\"identityId\":\"i\",\"undoStatus\":\"%s\",\"sendAt\":\"%s\",\"deliveryStatus\":{}}", letter->id, later ? "pending" : "final", at);
                c_put(s, type, id_, json);
                const Json *then = json_get(args, "onSuccessUpdateEmail") ? json_get(args, "onSuccessUpdateEmail")->child : NULL;
                if (then) {
                    Json *now = jmap_json_patched(&own, l, then);
                    Buf b = {0};
                    json_write(now, &b);
                    c_put(s, "Email", letter->id, b.p);
                    buf_free(&b);
                    char e_st[24];
                    c_state_text(s, "Email", e_st);
                    buf_fmt(&more, "[\"Email/set\",{\"accountId\":\"%s\",\"newState\":\"%s\",\"updated\":{\"%s\":null}},\"%s\"]", json_str(args, "accountId"), e_st, letter->id, cid);
                }
            } else {
                Buf b = {0};
                snprintf(id_, sizeof id_, "n%d", ++C.ids);
                json_write(x, &b);
                if (str_eq(type, "Email")) { // what a server adds
                    char at[24], add[300];
                    time_iso(at, time(NULL));
                    snprintf(add, sizeof add, ",\"threadId\":\"%s\",\"size\":%d,\"receivedAt\":\"%s\",\"blobId\":\"b-%s\",\"preview\":\"p\"}", id_, 2000 + C.ids, at, id_);
                    b.p[--b.n] = 0;
                    buf_str(&b, add);
                }
                c_put(s, type, id_, b.p);
                buf_free(&b);
            }
            if (*n_made < 40) snprintf(made_as[*n_made][0], 24, "%s", x->key), snprintf(made_as[(*n_made)++][1], 24, "%s", id_);
            jw_key(&yes, x->key); jw_obj(&yes); jw_kstr(&yes, "id", id_); jw_end_obj(&yes);
            arena_free(&own);
        }
        for (const Json *x = u ? u->child : NULL; x; x = x->next) {
            CThing *t = c_find(s, type, x->key);
            if (!t) { jw_key(&not_up, x->key); jw_raw(&not_up, "{\"type\":\"notFound\"}"); continue; }
            Arena own = {0};
            Buf b = {0};
            Json *now = jmap_json_patched(&own, json_parse(&own, t->json, strlen(t->json)), x);
            json_write(now, &b);
            c_put(s, type, x->key, b.p);
            buf_free(&b); arena_free(&own);
            jw_key(&up, x->key); jw_null(&up);
        }
        bool recalls = str_eq(type, "EmailSubmission") && u && u->child && !d && !json_get(args, "create"); // what only takes back needs no condition: elsewhere that name means nothing
        for (const Json *x = u ? u->child : NULL; x; x = x->next) recalls &= x->len == 1 && str_eq(json_str(x, "undoStatus"), "canceled");
        for (const Json *x = d ? d->child : NULL; x; x = x->next) {
            CThing *t = c_find(s, type, x->str);
            if (!t) { jw_key(&stays, x->str); jw_raw(&stays, "{\"type\":\"notFound\"}"); continue; }
            t->dead = true, t->changed = ++s->count;
            jw_str(&gone, x->str);
        }
        C.asked_without += !in && !tied && !recalls;
        jw_end_obj(&yes); jw_end_obj(&no); jw_end_obj(&up); jw_end_obj(&not_up); jw_end_arr(&gone); jw_end_obj(&stays);
        c_state_text(s, type, st);
        jw_kstr(&o, "newState", st);
        jw_key(&o, "created"); jw_raw(&o, yes.b.p); jw_key(&o, "notCreated"); jw_raw(&o, no.b.p); jw_key(&o, "updated"); jw_raw(&o, up.b.p); jw_key(&o, "notUpdated"); jw_raw(&o, not_up.b.p);
        jw_key(&o, "destroyed"); jw_raw(&o, gone.b.p); jw_key(&o, "notDestroyed"); jw_raw(&o, stays.b.p);
        buf_free(&yes.b); buf_free(&no.b); buf_free(&up.b); buf_free(&not_up.b); buf_free(&gone.b); buf_free(&stays.b);
    } else { answer = "error"; jw_kstr(&o, "type", "unknownMethod"); }
    jw_end_obj(&o);
    jw_arr(w); jw_str(w, answer); jw_raw(w, o.b.p); jw_str(w, cid); jw_end_arr(w);
    if (more.n) jw_raw(w, more.p);
    buf_free(&o.b); buf_free(&more);
    (void)arena;
}
static bool closing_do(HttpClient *c, const HttpReq *q, HttpRes *r) {
    *r = (HttpRes){0};
    if (q->on_data) { snprintf(r->err, 768, "Nobody there."); return false; }
    pthread_mutex_lock(&S.mu);
    C.requests++;
    const bool order = q->body && (strstr(q->body, "/set\"") || strstr(q->body, "/import\"")) && !strstr(q->body, "z9z9z9z9z9z9") && !strstr(q->body, "\"emails\":{}");
    if (C.down) { snprintf(r->err, 768, "Nobody there."); r->unsent = true; pthread_mutex_unlock(&S.mu); return false; }
    if (C.swap_at && (strstr(q->url, C.swap_at) || (q->body && order && strstr(q->body, C.swap_at)))) C.swap_at = NULL, C.front = 1, S.lines++; // a new connection has come to the other one
    if (C.swap_look && q->body && !order && strstr(q->body, C.swap_look) && C.skip-- <= 0) C.swap_look = NULL, C.front = 1, S.lines++;
    if (q->over && C.breaks > 0 && (order || strstr(q->url, "/upload/"))) C.breaks--, S.lines++;
    if (q->over && !(line_open(c) && c->number == q->over)) { S.strays++; snprintf(r->err, 768, "Stranger."); r->unsent = r->stranger = true; pthread_mutex_unlock(&S.mu); return false; }
    if (!line_open(c)) c->number = 1000000 + ++C.conn, atomic_store(&c->line, S.lines);
    r->over = c->number, r->closes = C.closes && !C.silent; // silent: it closes, and does not say so before
    r->status = 200;
    if (str_ends(q->url, "/session"))
        buf_str(&r->body, "{\"capabilities\":{\"urn:ietf:params:jmap:core\":{\"maxCallsInRequest\":16,\"maxObjectsInGet\":100,\"maxObjectsInSet\":100},\"urn:ietf:params:jmap:mail\":{},\"urn:ietf:params:jmap:submission\":{},"
            "\"urn:ietf:params:jmap:calendars\":{},\"urn:ietf:params:jmap:contacts\":{},\"urn:ietf:params:jmap:principals\":{}},\"accounts\":{\"A\":{\"name\":\"me\",\"isPersonal\":true,\"accountCapabilities\":{\"urn:ietf:params:jmap:mail\":{},"
            "\"urn:ietf:params:jmap:submission\":{\"maxDelayedSend\":2592000,\"submissionExtensions\":{\"FUTURERELEASE\":[]}},\"urn:ietf:params:jmap:calendars\":{},\"urn:ietf:params:jmap:contacts\":{},"
            "\"urn:ietf:params:jmap:principals\":{\"currentUserPrincipalId\":\"p1\"}}}},\"primaryAccounts\":{\"urn:ietf:params:jmap:core\":\"A\",\"urn:ietf:params:jmap:mail\":\"A\",\"urn:ietf:params:jmap:submission\":\"A\","
            "\"urn:ietf:params:jmap:calendars\":\"A\",\"urn:ietf:params:jmap:contacts\":\"A\",\"urn:ietf:params:jmap:principals\":\"A\"},\"apiUrl\":\"/api\",\"uploadUrl\":\"/upload/{accountId}\",\"downloadUrl\":\"/download/{accountId}/{blobId}\",\"state\":\"q\"}");
    else if (strstr(q->url, "/upload/")) {
        char said[90];
        snprintf(said, sizeof said, "{\"blobId\":\"up%d\",\"size\":%zu}", ++C.uploads, q->body_n);
        buf_str(&r->body, said);
    } else if (str_ends(q->url, "/api")) {
        Arena a = {0};
        char made_as[40][2][24];
        int n_made = 0;
        const Json *calls = json_get(json_parse(&a, q->body, q->body_n), "methodCalls");
        JW w = {0};
        jw_arr(&w);
        C.words += strstr(q->body, "\"text\":\"") != NULL && !order;
        for (const Json *x = calls->child; x; x = x->next) {
            Buf so_far = {0};
            buf_str(&so_far, w.b.p); buf_ch(&so_far, ']');
            const Json *done = json_parse(&a, so_far.p, so_far.n);
            buf_free(&so_far);
            c_call(json_at(x, 0)->str, json_at(x, 1), done, json_at(x, 2)->str, made_as, &n_made, &w, &a);
        }
        jw_end_arr(&w);
        buf_fmt(&r->body, "{\"methodResponses\":%s,\"sessionState\":\"%s\"}", w.b.p, C.front ? "r" : "q");
        buf_free(&w.b);
        arena_free(&a);
    } else r->status = 404;
    if (C.closes) c->number = 0;
    pthread_mutex_unlock(&S.mu);
    return true;
}
static void c_letter(int server, const char *id_, const char *subject, const char *box, bool draft) {
    char json[700], at[24];
    time_iso(at, 1800000000 + (server ? 7777 : 0) + C.s[server].n * 60);
    snprintf(json, sizeof json, "{\"threadId\":\"%s\",\"mailboxIds\":{\"%s\":true},\"keywords\":{%s},\"receivedAt\":\"%s\",\"size\":%d,\"subject\":\"%s\",\"preview\":\"p\",\"messageId\":[\"%s-%d@x.ge\"],\"blobId\":\"b-%s\",\"from\":[{\"name\":\"N\",\"email\":\"n@x.ge\"}]}",
             id_, box, draft ? "\"$draft\":true" : "", at, 1000 + C.s[server].n + server * 50, subject, id_, server, id_);
    c_put(&C.s[server], "Email", id_, json);
}
static void c_fill(void) { // both, with the same names for other things
    for (int k = 0; k < 2; k++) {
        CStore *s = &C.s[k];
        for (int i = 0; i < s->n; i++) free(s->t[i].json);
        *s = (CStore){0};
        static const char *const BOXES[][2] = {{"inbox", "Inbox"}, {"trash", "Trash"}, {"drafts", "Drafts"}, {"sent", "Sent"}, {"later", "Scheduled"}};
        for (int i = 0; i < COUNT(BOXES); i++) { char j[300]; snprintf(j, sizeof j, "{\"name\":\"%s\",\"parentId\":null,\"role\":\"%s\"}", BOXES[i][1], str_eq(BOXES[i][0], "later") ? "scheduled" : BOXES[i][0]); c_put(s, "Mailbox", BOXES[i][0], j); }
        c_put(s, "Mailbox", "b", k ? "{\"name\":\"Somebody else's\",\"parentId\":null,\"role\":null}" : "{\"name\":\"B\",\"parentId\":null,\"role\":null}");
        for (int i = 0; i < 6; i++) { char e[8], t[40]; snprintf(e, sizeof e, "e%d", i); snprintf(t, sizeof t, "%s %d", k ? "Theirs" : "Ours", i); c_letter(k, e, t, i == 5 ? "drafts" : "inbox", i == 5); }
        c_put(s, "Identity", "i", "{\"name\":\"Me\",\"email\":\"me@x.ge\"}");
        c_put(s, "Calendar", "home", "{\"name\":\"Home\",\"isDefault\":true,\"isVisible\":true,\"isSubscribed\":true,\"myRights\":{\"mayReadFreeBusy\":true,\"mayReadItems\":true,\"mayWriteAll\":true,\"mayWriteOwn\":true,\"mayShare\":true,\"mayDelete\":true},\"shareWith\":{\"p2\":{\"mayReadItems\":true}}}");
        c_put(s, "AddressBook", "book", "{\"name\":\"Book\",\"isDefault\":true,\"isSubscribed\":true,\"myRights\":{\"mayRead\":true,\"mayWrite\":true,\"mayShare\":true,\"mayDelete\":true}}");
        c_put(s, "CalendarEvent", "v1", k ? "{\"@type\":\"Event\",\"uid\":\"u-theirs\",\"title\":\"Theirs\",\"start\":\"2031-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}" : "{\"@type\":\"Event\",\"uid\":\"u-ours\",\"title\":\"Ours\",\"start\":\"2031-01-01T10:00:00\",\"calendarIds\":{\"home\":true}}");
        c_put(s, "ContactCard", "c1", k ? "{\"@type\":\"Card\",\"uid\":\"k-theirs\",\"name\":{\"full\":\"Theirs\"},\"addressBookIds\":{\"book\":true}}" : "{\"@type\":\"Card\",\"uid\":\"k-ours\",\"name\":{\"full\":\"Ours\"},\"addressBookIds\":{\"book\":true}}");
        *C.given[k] = 0;
    }
    C.front = 0, C.down = false, C.swap_at = C.swap_look = NULL, C.ignores = NULL;
    C.orders = C.asked_without = C.uploads = C.words = C.probes = C.refused = C.requests = 0;
}
static bool c_has(int server, const char *type, const char *id_, const char *what) { // under S.mu
    const CThing *t = c_find(&C.s[server], type, id_);
    return t && strstr(t->json, what);
}
