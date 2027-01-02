// Contacts, address books, events and calendars of the made-up server: a part of jmap.c, which includes it. Only where the mood is about them (SIM_CARDS, SIM_EVENTS) does the
// session name them. Each is kept as the JSON that is given out, and changed by paths (RFC 8620, 5.3). What the real servers do with it beside that is chosen by the seed (Server.alters and its like)
static const struct { const char *name, *in; char id; } THINGS[] = {[S_CALENDAR] = {"Calendar", NULL, 'c'}, [S_EVENT] = {"CalendarEvent", "calendarIds", 'v'}, [S_BOOK] = {"AddressBook", NULL, 'l'}, [S_CARD] = {"ContactCard", "addressBookIds", 'k'}};
static bool is_thing(int t) { return t >= S_CALENDAR && t <= S_CARD; }
static const char *thing_id(const Thing *t) { char f[8]; snprintf(f, sizeof f, "%c%%lld", THINGS[t->kind].id); return fmt(f, t->id); }
static Thing *thing_of(int kind, const char *id) {
    for (int i = 0; id && i < S->things.n; i++) if (S->things.v[i].kind == kind && !S->things.v[i].gone && str_eq(id, thing_id(&S->things.v[i]))) return &S->things.v[i];
    return NULL;
}
const J *thing_read(const Thing *t) { const J *j = js_read(t->json, strlen(t->json)); if (!j) sim_bug("no JSON is kept: %.300s", t->json); return j; }
static J *js_new(char t, const char *key, const char *s) { J *j = js_mem(sizeof *j); *j = (J){.t = t, .key = key, .s = s, .n = s ? strlen(s) : 0}; return j; }
static J *js_as(const J *v, const char *key) { J *j = js_mem(sizeof *j); *j = *v, j->key = key, j->next = NULL; return j; }
static J *patched_at(const J *o, const char *path, const J *v, bool *bad) { // v '0': it goes. What leads there has to be there
    const size_t n = strcspn(path, "/");
    char *name = js_mem(n + 1), *w = name;
    for (size_t i = 0; i < n; i++) if (path[i] == '~' && (path[i + 1] == '0' || path[i + 1] == '1')) *w++ = path[++i] == '1' ? '/' : '~'; else *w++ = path[i];
    J *out = js_as(o, o->key), **tail = &out->kid;
    bool there = false;
    out->kid = NULL, out->len = 0;
    #define TAKE(x) (*tail = (x), tail = &(*tail)->next, out->len++)
    for (const J *k = o->kid; k; k = k->next) {
        if (!str_eq(k->key, name)) { TAKE(js_as(k, k->key)); continue; }
        there = true;
        if (path[n]) { if (k->t != 'o') *bad = true; else TAKE(patched_at(k, path + n + 1, v, bad)); }
        else if (v->t != '0') TAKE(js_as(v, name));
    }
    if (!there && path[n]) *bad = true;
    else if (!there && v->t != '0') TAKE(js_as(v, name));
    #undef TAKE
    return out;
}
static const J *js_patched(const J *o, const J *patch, const char **bad) {
    for (const J *p = patch ? patch->kid : NULL; p; p = p->next) { bool no = false; o = patched_at(o, p->key, p, &no); if (no) { *bad = p->key; return NULL; } }
    return o;
}
static char *kept_json(const J *j) { Buf b = {0}; js_put(&b, j); char *s = w_dup(b.p); buf_free(&b); return s; }
static void thing_changes(int kind) { change(1u << kind); w_push(&S->times, ((SeqAt){S->seq, W->now})); }
static const J *as_kept(int kind, const J *j, bool made) { // what this server makes of it
    char now[24];
    time_iso(now, wall());
    if (kind == S_CARD && S->alters & ALTERS_KIND && !js_get(j, "kind")) j = patched_at(j, "kind", js_new('s', NULL, "individual"), &(bool){0});
    if (kind == S_CARD && S->alters & ALTERS_PRODID) j = patched_at(j, "prodId", js_new('0', NULL, NULL), &(bool){0});
    if (kind == S_EVENT && S->style && !js_get(j, "version")) j = patched_at(j, "version", js_new('s', NULL, "2.0"), &(bool){0});
    if (S->alters & ALTERS_UPDATED || kind == S_EVENT) { const char *at = js_mem(24); memcpy((char *)at, now, 21); j = patched_at(j, "updated", js_new('s', NULL, at), &(bool){0}); if (made && !js_get(j, "created")) j = patched_at(j, "created", js_new('s', NULL, at), &(bool){0}); }
    return j;
}
static Thing *thing_add(int kind, const J *j) { // as it will be given out
    int n = 0;
    for (int i = 0; i < S->things.n; i++) n += S->things.v[i].kind == kind;
    thing_changes(kind);
    w_push(&S->things, ((Thing){.kind = kind, .id = n + 1, .json = kept_json(j), .made = S->seq, .changed = S->seq, .born = W->now}));
    return &S->things.v[S->things.n - 1];
}
static void thing_is(Thing *t, const J *j) { w_free(t->json); t->json = kept_json(j); thing_changes(t->kind); t->changed = S->seq; }
static void thing_goes(Thing *t) { thing_changes(t->kind); t->gone = true, t->went = S->seq; }
// By somebody else, who sits at another computer
Thing *thing_new(Server *s, int kind, const char *json) { Server *was = at_; at_ = s; Thing *t = thing_add(kind, as_kept(kind, js_read(json, strlen(json)), true)); at_ = was; return t; }
void thing_patch(Server *s, Thing *t, const char *patch) {
    Server *was = at_;
    const char *bad = NULL;
    at_ = s;
    const J *j = js_patched(thing_read(t), js_read(patch, strlen(patch)), &bad);
    if (!j) sim_bug("the other computer writes what cannot be written: %s", patch);
    thing_is(t, as_kept(t->kind, j, false));
    at_ = was;
}
void thing_end(Server *s, Thing *t) { Server *was = at_; at_ = s; thing_goes(t); at_ = was; }
void server_things(Server *s) { // it keeps them from now on
    Server *was = at_;
    js_reset();
    at_ = s;
    S->keeps = true;
    static const char cal[] = "{\"name\":\"Calendar\",\"color\":\"#2c5f93\",\"isDefault\":true,\"isVisible\":true,\"isSubscribed\":true,\"sortOrder\":0,\"myRights\":{\"mayReadFreeBusy\":true,\"mayReadItems\":true,\"mayWriteAll\":true,\"mayWriteOwn\":true,\"mayUpdatePrivate\":true,\"mayRSVP\":true,\"mayShare\":true,\"mayDelete\":true}}",
                      book[] = "{\"name\":\"Contacts\",\"isDefault\":true,\"isSubscribed\":true,\"sortOrder\":0,\"myRights\":{\"mayRead\":true,\"mayWrite\":true,\"mayShare\":true,\"mayDelete\":true}}";
    thing_add(S_CALENDAR, js_read(cal, sizeof cal - 1)), thing_add(S_BOOK, js_read(book, sizeof book - 1));
    at_ = was;
}

// ── Methods ─────────────────────────────────────────────────────
static void thing_json(Buf *b, const Thing *t, const J *props) {
    Buf o = {0};
    buf_fmt(&o, "{\"id\":\"%s\",%s", thing_id(t), t->json + 1);
    object(b, o.p, props && props->t == 'a' ? props : NULL);
    buf_free(&o);
}
static void things_get(Call *c, int kind, const J *a, const J *want) {
    Buf lost = {0};
    int n = 0;
    char m[40];
    snprintf(m, sizeof m, "%s/get", THINGS[kind].name);
    get_begin(c->b, m, kind);
    for (int i = 0; (!want || want->t != 'a') && i < S->things.n; i++) if (S->things.v[i].kind == kind && !S->things.v[i].gone) { if (n++) buf_ch(c->b, ','); thing_json(c->b, &S->things.v[i], js_get(a, "properties")); }
    for (const J *k = want && want->t == 'a' ? want->kid : NULL; k; k = k->next) {
        const Thing *t = thing_of(kind, k->s);
        if (!t) { lost_id(&lost, k->s); continue; }
        if (n++) buf_ch(c->b, ',');
        thing_json(c->b, t, js_get(a, "properties"));
    }
    get_end(c->b, &lost);
    buf_free(&lost);
}
static void things_query(Call *c, int kind, const J *a) {
    const J *f = js_get(a, "filter");
    const char *uid = js_s(f, "uid");
    if (f && f->len && (S->no_uid || !uid || f->len > 1)) { buf_fmt(c->b, "[\"error\",{\"type\":\"unsupportedFilter\"}"); return; }
    int from = (int)js_n(a, "position", 0), limit = (int)js_n(a, "limit", 5000), n = 0, k = 0;
    buf_fmt(c->b, "[\"%s/query\",{\"accountId\":\"" ACCOUNT "\",\"queryState\":\"%s\",\"canCalculateChanges\":false,\"position\":%d,\"ids\":[", THINGS[kind].name, state(kind), from);
    for (int i = 0; i < S->things.n; i++) {
        const Thing *t = &S->things.v[i];
        if (t->kind != kind || t->gone || (uid && !str_eq(js_s(thing_read(t), "uid"), uid)) || n++ < from || k >= limit) continue;
        buf_fmt(c->b, "%s\"%s\"", k++ ? "," : "", thing_id(t));
    }
    buf_str(c->b, "]}");
}
static void things_changes(Call *c, int kind, const J *a) {
    u64 from;
    Buf v[3] = {0};
    bool knows = since(a, kind, &from);
    for (int i = 0; S->remembers && knows && i < S->times.n; i++) knows = S->times.v[i].seq <= from || W->now - S->times.v[i].at < S->remembers; // what came after that state lies too long ago
    if (!knows) { buf_fmt(c->b, "[\"error\",{\"type\":\"cannotCalculateChanges\"}"); return; }
    for (int i = 0; i < S->things.n; i++) {
        const Thing *t = &S->things.v[i];
        const int which = t->kind != kind ? -1 : t->gone ? t->went > from && t->made <= from ? 2 : -1 : t->made > from ? 0 : t->changed > from ? 1 : -1;
        if (which >= 0) buf_fmt(&v[which], "%s\"%s\"", v[which].n ? "," : "", thing_id(t));
    }
    buf_fmt(c->b, "[\"%s/changes\",{\"accountId\":\"" ACCOUNT "\",\"oldState\":\"%s\",\"newState\":\"%s\",\"hasMoreChanges\":false,\"created\":[%s],\"updated\":[%s],\"destroyed\":[%s]}", THINGS[kind].name, js_s(a, "sinceState"),
            state(kind), v[0].p ? v[0].p : "", v[1].p ? v[1].p : "", v[2].p ? v[2].p : "");
    for (int i = 0; i < 3; i++) buf_free(&v[i]);
}
static bool lies_somewhere(int kind, const J *j, const char **bad) { // in books, or calendars, that there are
    const J *in = THINGS[kind].in ? js_get(j, THINGS[kind].in) : NULL;
    bool any = !THINGS[kind].in;
    for (const J *k = in ? in->kid : NULL; k; k = k->next) { if (k->t != 'T') continue; if (!thing_of(kind == S_CARD ? S_BOOK : S_CALENDAR, k->key)) { *bad = THINGS[kind].in; return false; } any = true; }
    if (!any) *bad = THINGS[kind].in;
    return any;
}
static const char *dialect(int kind, const J *j) { // what this one does not know of an event: 0.15 speaks the edition of JSCalendar before this one
    static const char *const OLD[] = {"recurrenceRules", "replyTo"}, *const NEW[] = {"recurrenceRule", "organizerCalendarAddress"};
    for (int i = 0; kind == S_EVENT && i < 2; i++) { const char *no = (S->style ? OLD : NEW)[i]; if (js_get(j, no) && js_get(j, no)->t != '0') return no; }
    return NULL;
}
static void things_set(Call *c, int kind, const J *a) {
    Buf v[6] = {0};
    static const struct { const char *name; char o, z; } OUT[] = {{"created", '{', '}'}, {"notCreated", '{', '}'}, {"updated", '{', '}'}, {"notUpdated", '{', '}'}, {"destroyed", '[', ']'}, {"notDestroyed", '{', '}'}};
    const char *was = js_s(a, "ifInState"), *bad;
    // 0.15 takes the condition and does not look at it, for these; 1.3 looks, but for a kind of which there has never been anything
    if (was && S->style && S->at[kind] && !str_eq(was, state(kind))) { buf_str(c->b, "[\"error\",{\"type\":\"stateMismatch\"}"); return; }
    was = state(kind);
    const J *create = js_get(a, "create"), *update = js_get(a, "update"), *destroy = js_get(a, "destroy");
    #define ENTRY(i, key) (v[i].n ? buf_ch(&v[i], ',') : (void)0, js_str(&v[i], key))
    for (const J *k = create ? create->kid : NULL; k; k = k->next) {
        const char *uid = js_s(k, "uid");
        bad = dialect(kind, k);
        if (bad || !lies_somewhere(kind, k, &bad)) { ENTRY(1, k->key), buf_ch(&v[1], ':'), invalid(&v[1], bad); continue; }
        const Thing *has = NULL;
        for (int i = 0; uid && S->one_uid && i < S->things.n && !has; i++) if (S->things.v[i].kind == kind && !S->things.v[i].gone && str_eq(js_s(thing_read(&S->things.v[i]), "uid"), uid)) has = &S->things.v[i];
        if (has) { W->refused = W->now; ENTRY(1, k->key), buf_fmt(&v[1], ":{\"type\":\"invalidProperties\",\"properties\":[\"uid\"],\"description\":\"%s with UID already exists.\"}", kind == S_CARD ? "A contact" : "An event"); continue; }
        const J *j = as_kept(kind, k, true);
        if (!uid) { char *u = js_mem(40); snprintf(u, 40, "given-%llu", (unsigned long long)S->seq); j = patched_at(j, "uid", js_new('s', NULL, u), &(bool){0}); }
        const Thing *t = thing_add(kind, j);
        things_written(S, t, NULL);
        ENTRY(0, k->key), buf_fmt(&v[0], ":{\"id\":\"%s\"}", thing_id(t));
    }
    for (const J *k = update ? update->kid : NULL; k; k = k->next) {
        Thing *t = thing_of(kind, k->key);
        bad = NULL;
        const J *j = t ? js_patched(thing_read(t), k, &bad) : NULL;
        if (!t) { ENTRY(3, k->key), buf_str(&v[3], ":{\"type\":\"notFound\"}"); continue; }
        if (!j || (bad = dialect(kind, k)) || !lies_somewhere(kind, j, &bad)) { ENTRY(3, k->key), buf_ch(&v[3], ':'); if (j) invalid(&v[3], bad); else W->refused = W->now, buf_str(&v[3], "{\"type\":\"invalidPatch\",\"description\":"), js_str(&v[3], bad), buf_ch(&v[3], '}'); continue; }
        const J *old = thing_read(t);
        thing_is(t, as_kept(kind, j, false));
        things_written(S, t, old);
        ENTRY(2, k->key), buf_str(&v[2], ":null");
    }
    for (const J *k = destroy ? destroy->kid : NULL; k; k = k->next) {
        Thing *t = thing_of(kind, k->s);
        if (!t) { ENTRY(5, k->s), buf_str(&v[5], ":{\"type\":\"notFound\"}"); continue; }
        thing_goes(t);
        things_gone(S, t);
        ENTRY(4, k->s);
    }
    #undef ENTRY
    buf_fmt(c->b, "[\"%s/set\",{\"accountId\":\"" ACCOUNT "\",\"oldState\":\"%s\",\"newState\":\"%s\"", THINGS[kind].name, was, state(kind));
    for (int i = 0; i < 6; i++) { if (v[i].n) buf_fmt(c->b, ",\"%s\":%c%s%c", OUT[i].name, OUT[i].o, v[i].p, OUT[i].z); buf_free(&v[i]); }
    buf_ch(c->b, '}');
}
static bool things_call(Call *c, const char *m, const J *a, const J *want) { // false: it is about something else
    int kind = -1;
    size_t n = 0;
    for (int i = S_CALENDAR; i <= S_CARD && S->keeps; i++) { const size_t k = strlen(THINGS[i].name); if (!strncmp(m, THINGS[i].name, k) && m[k] == '/') kind = i, n = k + 1; }
    if (kind < 0) return false;
    if (str_eq(m + n, "get")) things_get(c, kind, a, want);
    else if (str_eq(m + n, "set")) things_set(c, kind, a);
    else if (str_eq(m + n, "query") && THINGS[kind].in) things_query(c, kind, a);
    else if (str_eq(m + n, "changes")) things_changes(c, kind, a);
    else return false;
    return true;
}
