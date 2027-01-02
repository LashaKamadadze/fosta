// uses: base/base.c base/json.c base/loop.c mail/model.c mail/lists.c mail/search.c mail/act.c mail/draft.c pim/outlook*.c mail/draft_json.c mail/parts.c mail/plain.c mail/rules.c mail/calmodel.c mail/people.c mail/persons.c mail/demo.c mail/demoart.c mail/demoletters.c mail/demopages.c mail/jmap_map.c pim/ics.c pim/ics_line.c pim/ics_rule.c pim/zone.c pim/sieve.c pim/vcard.c pim/mime.c pim/mime_code.c pim/mime_head.c pim/mime_write.c pim/charset.c crypto/base64.c crypto/hash.c html/*.c font/*.c draw/*.c sys/box.c sys/box_lock.c net/url.c pim/box_text.c sys/box_image.c
// Contacts beside other programs and other computers: a card on a server full of things that Fosta does not show, and stories of
// edits, merges, imports, deletions, undo and redo, while another computer writes into the same cards. After each step the server's
// card differs from the one before only where the person has changed something.   STORIES=20000 SEED=7 b/obj/tests/cards
#define main model_main
#include "test_model.c" // for its engine of stubs
#undef main
#include "mail/jmap.h"

// ── Chance ──────────────────────────────────────────────────────
static u64 luck;
static u32 roll(u32 n) { luck ^= luck << 13; luck ^= luck >> 7; luck ^= luck << 17; return (u32)(luck >> 20) % n; }
#define PICK(list) list[roll(COUNT(list))]

// ── The server: cards as it has them, and what another computer writes ──
typedef struct { char jid[12]; char *json; char uid[60]; } Card;
static Vec(Card) server;            // the truth
static Vec(Card) store;             // what this program was told last
static struct { char ref[12], jid[12]; } made[4000];
static int n_made, jids;
static bool offline;
static const char *story_of;        // for the messages
static u64 story_seed;
static int story_step, wrong;
static void say_wrong(const char *what, const char *a, const char *b) {
    bad++;
    if (wrong++ < 12) printf("story %llu, step %d (%s): %s\n    %.*s\n    %.*s\n", (unsigned long long)story_seed, story_step, story_of, what, getenv("SEED") ? 5000 : 250, a ? a : "", getenv("SEED") ? 5000 : 250, b ? b : "");
}
static Card *card_in(void *list, const char *jid) { typeof(server) *l = list; for (int i = 0; i < l->n; i++) if (str_eq(l->v[i].jid, jid)) return &l->v[i]; return NULL; }
static const char *uid_in(const char *json) { static char u[60]; const char *s = strstr(json, "\"uid\":\""); snprintf(u, sizeof u, "%.*s", s ? (int)strcspn(s + 7, "\"") : 0, s ? s + 7 : ""); return u; }
static void card_put(void *list, const char *jid, const char *json) {
    typeof(server) *l = list;
    Card *c = card_in(l, jid);
    if (c) { char *new = xstrdup(json); free(c->json); c->json = new; memcpy(c->uid, uid_in(json), sizeof c->uid); return; }
    Card x = {.json = xstrdup(json)};
    snprintf(x.jid, sizeof x.jid, "%s", jid);
    memcpy(x.uid, uid_in(json), sizeof x.uid);
    vec_push(l, x);
}
static void card_out(void *list, const char *jid) { typeof(server) *l = list; for (int i = l->n; i-- > 0;) if (str_eq(l->v[i].jid, jid)) { free(l->v[i].json); vec_del(l, i); } }
static void cards_clear(void *list) { typeof(server) *l = list; for (int i = 0; i < l->n; i++) free(l->v[i].json); vec_free(l); }
static const char *real(const char *jid) { for (int i = n_made; *jid == '#' && i-- > 0;) if (str_eq(made[i].ref, jid)) return made[i].jid; return jid; }

// RFC 8620, 5.3, written once more and as strictly as a server may be: what a path leads through has to be there
static bool set_path(Arena *a, Json *o, const char *path, const Json *v) {
    char part[300];
    size_t n = strcspn(path, "/"), k = 0;
    for (size_t i = 0; i < n && k < sizeof part - 1; i++) part[k++] = path[i] == '~' && i + 1 < n ? (++i, path[i] == '1' ? '/' : '~') : path[i];
    part[k] = 0;
    Json **at = &o->child;
    while (*at && strcmp((*at)->key, part)) at = &(*at)->next;
    if (path[n]) return *at && (*at)->type == J_OBJ && set_path(a, *at, path + n + 1, v);
    if (v->type == J_NULL) { if (*at) *at = (*at)->next, o->len--; return true; }
    Json *x = arena_alloc(a, sizeof *x), *next = *at ? (*at)->next : NULL;
    *x = *v;
    x->key = arena_strndup(a, part, k);
    x->next = next;
    if (!*at) o->len++;
    *at = x;
    return true;
}
static char *text_json(const Json *j) { Buf b = {0}; json_write(j, &b); return b.p; }
static Json *read_json(Arena *a, const char *s) { return json_parse(a, s, strlen(s)); }
static bool server_patch(const char *jid, const char *patch) {
    Arena a = {0};
    Card *c = card_in(&server, jid);
    Json *o = c ? read_json(&a, c->json) : NULL, *p = read_json(&a, patch);
    bool ok = o && p;
    for (const Json *x = ok ? p->child : NULL, *next; x && ok; x = next) next = x->next, ok = set_path(&a, o, x->key, x);
    if (ok) { char *t = text_json(o); card_put(&server, jid, t); free(t); }
    arena_free(&a);
    return ok;
}
static char *card_told(const char *kind, const char *jid) { // as the engine tells it: the last news, with what is still on its way
    if (str_eq(kind, "uid")) { for (int i = 0; i < store.n; i++) if (str_eq(store.v[i].uid, jid)) return xstrdup(store.v[i].jid); return NULL; }
    if (!str_eq(kind, "ContactCard") || *jid == '#') return NULL;
    const Card *c = card_in(&store, jid);
    char *t = c ? xstrdup(c->json) : NULL;
    for (int i = 0; t && i < ops.n; i++) {
        if (ops.v[i]->type != OP_PUT || !ops.v[i]->n || !str_eq(real(ops.v[i]->jids[0]), jid)) continue;
        char *next = object_patched_json(t, ops.v[i]->json);
        free(t);
        t = next;
    }
    return t;
}
static void sync_up(void) { // what the server has is told to the program
    Arena a = {0};
    for (int i = store.n; i-- > 0;) if (!card_in(&server, store.v[i].jid)) { char jid[12]; memcpy(jid, store.v[i].jid, 12); model_contact_gone(1, jid); card_out(&store, jid); }
    for (int i = 0; i < server.n; i++) card_put(&store, server.v[i].jid, server.v[i].json);
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < server.n; i++) {
        char *t = card_told("ContactCard", server.v[i].jid);
        const Json *j = read_json(&a, t), *members = json_get(j, "members");
        Contact *c = model_contact(1, server.v[i].jid);
        ContactPhoto photo;
        if (!pass) jmap_contact_from_json(j, c, &photo);
        else if (c->is_group) {
            c->members.n = 0;
            for (const Json *x = members ? members->child : NULL; x; x = x->next)
                for (int k = 0; k < server.n; k++) if (str_eq(server.v[k].uid, x->key)) vec_push(&c->members, model_contact(1, server.v[k].jid)->id);
        }
        free(t);
    }
    arena_free(&a);
    model_changed(CH_CONTACTS);
}
static const char *unmade; // the server does not make a card with this in it (970)
static void ops_go(void) { // the line is there: everything goes up in its order
    u32 failed = 0; // the group of a merge whose first order was refused: nothing else of it is done (960)
    for (int i = 0; i < ops.n; i++) {
        Op *o = ops.v[i];
        if (!str_eq(o->kind, "ContactCard") || (o->group && o->group == failed && (o->type == OP_DEL || o->n))) continue; // those that are made anew do not wait for one another
        if (o->type == OP_DEL) {
            const Card *c = card_in(&server, real(o->jids[0]));
            Arena a = {0};
            const bool wrote = c && o->group && jmap_card_news(read_json(&a, o->json), read_json(&a, c->json)); // (961)
            if (!wrote) card_out(&server, real(o->jids[0]));
            else if (getenv("TALE")) printf("   it stays, for it was: %s\n   and is: %s\n", o->json, c->json);
            arena_free(&a);
            continue;
        }
        if (!o->n) {
            char jid[12], *json = o->json;
            snprintf(jid, sizeof jid, "c%d", ++jids);
            Arena a = {0};
            CHECK(!strstr(json, "/\"") && !json_get(read_json(&a, json), "id"));
            arena_free(&a);
            if (unmade && strstr(json, unmade)) { failed = o->group; continue; }
            card_put(&server, jid, json); card_put(&store, jid, json);
            snprintf(made[n_made].ref, 12, "#%d", o->temp); memcpy(made[n_made++].jid, jid, 12);
            contact_made(made[n_made - 1].ref, jid);
            continue;
        }
        const char *jid = real(o->jids[0]);
        Arena a = {0};
        const Card *s = card_in(&server, jid); // the engine looks once more before it sends
        char *fine = s ? text_json(jmap_card_fitted(&a, card_in(&store, jid) ? read_json(&a, card_in(&store, jid)->json) : NULL, read_json(&a, s->json), read_json(&a, o->json))) : NULL;
        if (!s && o->group) failed = o->group;
        if (s && !server_patch(jid, fine)) say_wrong("the server refuses this", fine, s->json);
        if (card_in(&store, jid)) { char *t = object_patched_json(card_in(&store, jid)->json, o->json); card_put(&store, jid, t); free(t); } // as the engine notes it, before the next news come
        free(fine);
        arena_free(&a);
    }
    ops_clear();
    sync_up();
}

// ── Cards full of what is not shown here ────────────────────────
static const char *const GIVEN[] = {"Nino", "Giorgi", "ნინო", "Ana", "Maria del Carmen", "نينو", "田中", "Zoë", "Q/R", "T~i"};
static const char *const FAMILY[] = {"Beridze", "ბერიძე", "Lomidze", "García López", "Smith", "von der Leyen"};
static const char *const WORDS[] = {"Letters", "Kiln & Sons", "a \"quoted\" one", "back\\slash", "ქვა", "slash/tilde~", "Post", "Choir", "x"};
static const char *const WORDS_[] = {"Letters", "Kiln & Sons", "a \\\"quoted\\\" one", "two\\nlines", "ქვა", "slash/tilde~", "Post", "Choir", "x"}; // the same, as JSON
static const char *const CONTEXT[] = {"\"contexts\":{\"work\":true}", "\"contexts\":{\"private\":true}", "\"contexts\":{\"private\":true,\"billing\":true}", "\"label\":\"Boat\"", "\"contexts\":{\"work\":true},\"label\":\"Boss/desk\"", "\"pref\":1", "\"x.example:seen\":[1,{\"a\":null}]", ""};
static int serial;
static void entry(Buf *b, int *n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void entry(Buf *b, int *n, const char *fmt, ...) { // {"k7": {..., and something of another program
    static const char *const KEYS[] = {"k%d", "%d", "a/b%d", "~%d", "ge.phone-%d"};
    va_list ap;
    char key[40];
    snprintf(key, sizeof key, PICK(KEYS), ++serial); // NOLINT: the formats above
    buf_fmt(b, "%s\"%s\":{", (*n)++ ? "," : "", key);
    va_start(ap, fmt);
    char t[600];
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    buf_str(b, t);
    const char *more = PICK(CONTEXT);
    if (*more) buf_fmt(b, ",%s", more);
    if (!roll(3)) buf_fmt(b, ",\"vendor.example:n\":%u", roll(1000));
    buf_ch(b, '}');
}
#define MAP(name, most, ...) do { int n_ = 0, m_ = (int)roll((most) + 1); if (m_) { buf_str(&b, ",\"" name "\":{"); while (n_ < m_) entry(&b, &n_, __VA_ARGS__); buf_ch(&b, '}'); } } while (0)
static char *random_card(bool group) {
    Buf b = {0};
    const char *given = PICK(GIVEN), *family = PICK(FAMILY);
    buf_fmt(&b, "{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"%s%u\",\"created\":\"2020-01-01T00:00:00Z\",\"addressBookIds\":{\"b1\":true},\"prodId\":\"x\"", roll(2) ? "urn:uuid:" : "u-", ++serial);
    if (group) {
        buf_fmt(&b, ",\"kind\":\"group\",\"name\":{\"full\":\"Group %d\"},\"members\":{\"urn:uuid:nobody/here\":true", serial);
        for (int i = 0; i < server.n; i++) if (roll(2)) buf_fmt(&b, ",\"%s\":true", server.v[i].uid);
        buf_str(&b, "}}");
        return b.p;
    }
    switch (roll(4)) {
    case 0: buf_fmt(&b, ",\"name\":{\"full\":\"%s %s\"}", given, family); break;
    case 1: buf_fmt(&b, ",\"name\":{\"components\":[{\"kind\":\"given\",\"value\":\"%s\",\"phonetic\":\"x\"},{\"kind\":\"surname\",\"value\":\"%s\"}],\"isOrdered\":true}", given, family); break;
    case 2: buf_fmt(&b, ",\"name\":{\"full\":\"Dr. %s %s\",\"components\":[{\"kind\":\"title\",\"value\":\"Dr.\"},{\"kind\":\"given\",\"value\":\"%s\"},{\"kind\":\"surname\",\"value\":\"%s\"}],\"isOrdered\":true,\"sortAs\":{\"surname\":\"zz\"}}", given, family, given, family); break;
    default: buf_fmt(&b, ",\"name\":{\"components\":[{\"kind\":\"surname\",\"value\":\"%s\"},{\"kind\":\"separator\",\"value\":\", \"},{\"kind\":\"given\",\"value\":\"%s\"}],\"isOrdered\":true}", family, given);
    }
    MAP("emails", 3, "\"address\":\"p%d@x.example\"", serial);
    MAP("phones", 3, "\"number\":\"%s+99559900%04d\",\"features\":{%s\"voice\":true}", roll(2) ? "tel:" : "", serial, roll(2) ? "\"mobile\":true," : "");
    MAP("addresses", 2, "\"components\":[{\"kind\":\"name\",\"value\":\"%s\"},{\"kind\":\"number\",\"value\":\"%d\"},{\"kind\":\"locality\",\"value\":\"Tbilisi\"},{\"kind\":\"country\",\"value\":\"Georgia\"}],\"countryCode\":\"GE\",\"coordinates\":\"geo:1,2\"%s",
        "Rustaveli Ave", serial, roll(2) ? ",\"full\":\"12 Rustaveli Ave\\nTbilisi\"" : "");
    MAP("links", 2, "\"uri\":\"https://x.ge/%d\"", serial);
    MAP("onlineServices", 2, "\"service\":\"%s\",\"uri\":\"xmpp:n%d@x.example\",\"user\":\"@n\"", roll(2) ? "XMPP" : "Mastodon", serial);
    MAP("organizations", 2, "\"name\":\"%s\",\"units\":[{\"name\":\"%s\"}]", PICK(WORDS_), PICK(WORDS_));
    MAP("titles", 2, "\"name\":\"%s\",\"kind\":\"%s\"", PICK(WORDS_), roll(2) ? "title" : "role");
    MAP("nicknames", 2, "\"name\":\"%s\"", PICK(WORDS_));
    MAP("notes", 2, "\"note\":\"%s %d\",\"author\":{\"name\":\"me\"}", PICK(WORDS_), serial);
    MAP("personalInfo", 2, "\"kind\":\"hobby\",\"value\":\"%s\"", PICK(WORDS_));
    MAP("cryptoKeys", 1, "\"uri\":\"https://x.ge/key%d\"", serial);
    if (roll(2)) buf_fmt(&b, ",\"anniversaries\":{\"w\":{\"kind\":\"wedding\",\"date\":{\"@type\":\"PartialDate\",\"year\":2015,\"month\":6,\"day\":7}}%s}", roll(2) ? ",\"z\":{\"kind\":\"birth\",\"date\":{\"@type\":\"PartialDate\",\"year\":1990,\"month\":5,\"day\":24},\"place\":{\"full\":\"Kutaisi\"}}" : "");
    if (roll(2)) buf_fmt(&b, ",\"keywords\":{\"family\":true%s}", roll(2) ? ",\"favorite\":true" : "");
    if (roll(2)) buf_str(&b, ",\"relatedTo\":{\"urn:uuid:9/9\":{\"relation\":{\"spouse\":true}}},\"language\":\"ka\",\"localizations\":{\"en\":{\"name/full\":\"N\"}}");
    buf_ch(&b, '}');
    return b.p;
}

// ── What differs between two cards ──────────────────────────────
typedef struct { char *path, *value; } Leaf;
typedef Vec(Leaf) Leaves;
static void leaves_of(const Json *j, const char *path, Leaves *out) {
    if (j->type == J_OBJ) {
        for (const Json *x = j->child; x; x = x->next) {
            if (str_eq(x->key, "@type")) continue;
            Buf b = {0};
            buf_fmt(&b, "%s%s", path, *path ? "\x1f" : "");
            buf_str(&b, x->key);
            leaves_of(x, b.p, out);
            buf_free(&b);
        }
        return;
    }
    vec_push(out, ((Leaf){xstrdup(path), text_json(j)}));
}
static Leaves leaves(const char *card) { Arena a = {0}; Leaves l = {0}; if (card) leaves_of(read_json(&a, card), "", &l); arena_free(&a); return l; }
static void leaves_free(Leaves *l) { for (int i = 0; i < l->n; i++) free(l->v[i].path), free(l->v[i].value); vec_free(l); }
static const char *leaf(const Leaves *l, const char *path) { for (int i = 0; i < l->n; i++) if (!strcmp(l->v[i].path, path)) return l->v[i].value; return NULL; }
typedef struct { char jid[12], top[40], key[80], props[60]; int at; } Touch; // key "": any new one, or the only one; props: only these, "" all; at: when
typedef Vec(Touch) Touches;
static bool touched(const Touches *t, int since, const char *jid, const char *path, bool entry_too, bool fresh) {
    char top[40], key[80] = "", prop[80] = "";
    const char *a = strchr(path, '\x1f'), *b = a ? strchr(a + 1, '\x1f') : NULL;
    snprintf(top, sizeof top, "%.*s", a ? (int)(a - path) : 39, path);
    if (a) snprintf(key, sizeof key, "%.*s", b ? (int)(b - a - 1) : 79, a + 1);
    if (b) snprintf(prop, sizeof prop, "%.*s", (int)strcspn(b + 1, "\x1f"), b + 1);
    for (int i = 0; i < t->n; i++) {
        const Touch *x = &t->v[i];
        if (x->at < since || (*jid && strcmp(x->jid, jid)) || strcmp(x->top, top)) continue;
        if (*x->key ? strcmp(x->key, key) : !fresh) continue;
        const char *flag = b ? strchr(b + 1, '\x1f') : NULL; // of the contexts only home and work are shown, of the features only mobile and fax
        if (flag && !entry_too && strstr(x->props, "features") && !(str_eq(prop, "contexts") ? str_eq(flag + 1, "work") || str_eq(flag + 1, "private") : str_eq(flag + 1, "mobile") || str_eq(flag + 1, "cell") || str_eq(flag + 1, "fax"))) continue;
        if (!*x->props || entry_too || !*prop || strstr(x->props, prop)) return true;
    }
    return false;
}
// Whatever is not among the touched is as it was
static const char *step_from, *step_other; // of back_or_again: the card just before the step, and what it was on the other side of the step
static void only_there(const char *what, const char *jid, const char *was, const char *now, const Touches *t, int since, bool entries) {
    Leaves a = leaves(was), b = leaves(now);
    Leaves from = leaves(step_from), other = leaves(step_other);
    Arena arena = {0};
    const Json *w = read_json(&arena, was);
    for (int pass = 0; pass < 2; pass++) {
        const Leaves *x = pass ? &b : &a, *y = pass ? &a : &b;
        for (int i = 0; i < x->n; i++) {
            const char *v = leaf(y, x->v[i].path);
            if (v && !strcmp(v, x->v[i].value)) continue;
            // It was so before this step, and the step had nothing to do with it: an earlier one that was done again (a merge brings back what the other card has), which was looked at then
            const char *p_ = x->v[i].path, *is = leaf(&b, p_), *before = leaf(&from, p_), *one = leaf(&a, p_), *two = leaf(&other, p_);
            if (step_from && step_other && str_eq(is, before) && str_eq(one, two)) continue;
            char top[40], key[80] = "";
            const char *s = strchr(x->v[i].path, '\x1f');
            snprintf(top, sizeof top, "%.*s", s ? (int)(s - x->v[i].path) : 39, x->v[i].path);
            if (s) snprintf(key, sizeof key, "%.*s", (int)strcspn(s + 1, "\x1f"), s + 1);
            if (touched(t, since, jid, x->v[i].path, entries, !json_get(json_get(w, top), key))) continue;
            Buf say = {0};
            buf_fmt(&say, "%s: %s %s changed: %s -> %s", what, jid, x->v[i].path, pass ? v ? v : "nothing" : x->v[i].value, pass ? x->v[i].value : v ? v : "nothing");
            for (char *c = say.p; *c; c++) if (*c == '\x1f') *c = '/';
            say_wrong(say.p, was, now);
            buf_free(&say);
            i = x->n;
        }
    }
    arena_free(&arena);
    leaves_free(&a); leaves_free(&b); leaves_free(&from); leaves_free(&other);
}

// ── A story ─────────────────────────────────────────────────────
typedef Vec(Card) Cards;
typedef struct { Cards before, after; int at; Touches mine; bool offline; } Step; // after: nobody in it means that all were gone. offline: it was not seen
static Vec(Step) past, future;
static Touches theirs;              // what the other computer has written
static int clock_;                  // counts everything that happens
static void cards_copy(Cards *to, const void *from) { const typeof(server) *f = from; for (int i = 0; i < f->n; i++) card_put(to, f->v[i].jid, f->v[i].json); }
static void step_free(Step *s) { cards_clear(&s->before); cards_clear(&s->after); vec_free(&s->mine); }
static void steps_clear(void *l) { typeof(past) *v = l; for (int i = 0; i < v->n; i++) step_free(&v->v[i]); vec_free(v); }
static void touch_(Touches *t, const char *jid, const char *top, const char *key, const char *props) {
    Touch x = {.at = clock_};
    snprintf(x.jid, sizeof x.jid, "%s", jid); snprintf(x.top, sizeof x.top, "%s", top); snprintf(x.key, sizeof x.key, "%s", key ? key : ""); snprintf(x.props, sizeof x.props, "%s", props ? props : "");
    vec_push(t, x);
}
static const struct { const char *top, *prop, *text; } KINDS[] = {{"emails", "address", "address"}, {"phones", "number", "number"}, {"addresses", "full", "full components coordinates countryCode"}, {"links", "uri", "uri"}, {"onlineServices", "uri", "uri"}};
static typeof(((Contact *)NULL)->emails) *list_of(Contact *c, int k) { return (void *[]){&c->emails, &c->phones, &c->addresses, &c->links}[k]; }
static bool nth_entry(const Json *card, int kind, int at, char top[40], char key[80]) { // the entry of the line that is shown there
    for (int k = kind; k < (kind == 3 ? 5 : kind + 1); k++) {
        const Json *map = json_get(card, KINDS[k].top);
        for (const Json *e = map ? map->child : NULL; e; e = e->next) if (!at--) { snprintf(top, 40, "%s", KINDS[k].top); snprintf(key, 80, "%s", e->key); return true; }
    }
    return false;
}
static bool mail_entry(const Json *card, const char *address, char key[80]) { // the one that is liked best stands first
    const Json *map = json_get(card, "emails");
    for (const Json *e = map ? map->child : NULL; e; e = e->next) if (str_eq(json_str(e, "address"), address)) { snprintf(key, 80, "%s", e->key); return true; }
    return false;
}
static const char *first_key(const Json *card, const char *top, const char *kind) { const Json *map = json_get(card, top); for (const Json *e = map ? map->child : NULL; e; e = e->next) if (!kind || str_eq(json_str(e, "kind"), kind)) return e->key; return NULL; }
static const char *shown_key(const Json *card, const char *top, const char *prop) { const Json *map = json_get(card, top); for (const Json *e = map ? map->child : NULL; e; e = e->next) if (json_str(e, prop) && *json_str(e, prop)) return e->key; return NULL; }
static Contact *somebody(bool group) { Contact *c = NULL; for (int i = 0; i < 20; i++) { c = contact_count() ? contact_at((int)roll((u32)contact_count())) : NULL; if (c && c->is_group == group && *c->jid != '#') return c; } return NULL; }
static bool same_shown(const Contact *a, const Contact *b) {
    #define EQ(f) str_eq(a->f ? a->f : "", b->f ? b->f : "")
    bool same = EQ(name) && EQ(company) && EQ(title) && EQ(nickname) && EQ(notes) && a->birthday == b->birthday && a->favorite == b->favorite;
    for (int k = 0; k < 4 && same; k++) { // the order too
        const typeof(a->emails) *x = list_of((Contact *)a, k), *y = list_of((Contact *)b, k);
        same = x->n == y->n;
        for (int i = 0; same && i < x->n; i++) { bool found = false; for (int j = 0; j < y->n; j++) found |= str_eq(x->v[i].value, y->v[j].value) && str_ieq(x->v[i].label, y->v[j].label); same = found; }
    }
    return same;
}
static char *shown_text(const Contact *c) { return contact_to_json(c, NULL); }
static void step_done(Step *s, const Contact *want, const char *jid_) {
    char jid[12];
    snprintf(jid, sizeof jid, "%s", jid_ ? jid_ : "");
    if (offline) { s->offline = true; if (want) kind_contact.free((void *)want); vec_push(&past, *s); steps_clear(&future); return; }
    if (want) { // seen at once, before anything has gone out
        const Contact *is = contact_get(want->id);
        if (!is || !same_shown(is, want)) { char *a = shown_text(want), *b = is ? shown_text(is) : NULL; say_wrong("not seen at once", a, b); free(a); free(b); }
    }
    ops_go();
    for (int i = 0; i < s->before.n; i++) {
        const Card *now = card_in(&server, s->before.v[i].jid);
        if (now) only_there("the person's step", now->jid, s->before.v[i].json, now->json, &s->mine, s->at, false);
        else if (!touched(&s->mine, s->at, s->before.v[i].jid, "gone", true, true)) say_wrong("a card is gone", s->before.v[i].json, NULL);
    }
    Contact *is = want ? contact_get(want->id) : NULL;
    if (want && (!is || !same_shown(is, want))) { char *a = shown_text(want), *b = is ? shown_text(is) : NULL; say_wrong("not what the person has written", a, b); free(a); free(b); }
    if (want) kind_contact.free((void *)want);
    cards_copy(&s->after, &server);
    vec_push(&past, *s);
    steps_clear(&future);
}
static Step step_begin(void) { Step s = {.at = ++clock_}; cards_copy(&s.before, &server); return s; }
static void person_edits(void) {
    Contact *c = somebody(false);
    if (!c) return;
    Step s = step_begin();
    Contact *t = kind_contact.copy(c);
    Arena a = {0};
    char *text = card_told("ContactCard", c->jid), top[40], key[80], value[120];
    const Json *card = read_json(&a, text);
    const char *k;
    bool removed = false;
    snprintf(value, sizeof value, "%s %d", PICK(WORDS), ++serial);
    switch (roll(12)) {
    case 0: story_of = "name"; set_str(&t->name, roll(2) ? value : PICK(GIVEN)); touch_(&s.mine, c->jid, "name", NULL, NULL); for (const Json *x = json_get(card, "name") ? json_get(card, "name")->child : NULL; x; x = x->next) touch_(&s.mine, c->jid, "name", x->key, NULL); break;
    case 1: story_of = "company"; k = shown_key(card, "organizations", "name"); if (roll(3)) set_str(&t->company, value); else free(t->company), t->company = NULL, removed = true; touch_(&s.mine, c->jid, "organizations", k, k ? "name" : NULL); break;
    case 2: story_of = "title"; k = shown_key(card, "titles", "name"); set_str(&t->title, value); touch_(&s.mine, c->jid, "titles", k, k ? "name" : NULL); break;
    case 3: story_of = "note"; k = shown_key(card, "notes", "note"); set_str(&t->notes, value); touch_(&s.mine, c->jid, "notes", k, k ? "note" : NULL); break;
    case 4: story_of = "birthday"; k = first_key(card, "anniversaries", "birth"); t->birthday = roll(3) ? (int)(roll(2) * 1980 * 10000 + (roll(12) + 1) * 100 + roll(28) + 1) : 0; touch_(&s.mine, c->jid, "anniversaries", k, t->birthday && k ? "date" : NULL); break;
    case 5: story_of = "star"; t->favorite = !t->favorite; touch_(&s.mine, c->jid, "keywords", "favorite", NULL); break;
    default: {
        const int kind = (int)roll(4), how = (int)roll(4);
        typeof(t->emails) *l = list_of(t, kind);
        static const char *const LABELS[] = {"home", "work", "Boat", "", "mobile", "fax", "workfax"};
        const int at = l->n ? (int)roll((u32)l->n) : 0;
        story_of = (const char *const[]){"line added", "line removed", "label changed", "line changed"}[how];
        if (!how || !l->n || !nth_entry(card, kind, at, top, key)) { vec_push(l, ((Field){xstrdup(LABELS[roll(4)]), xstrdup(value)})); touch_(&s.mine, c->jid, KINDS[kind].top, NULL, NULL); break; }
        if (!kind) mail_entry(card, l->v[at].value, key);
        if (how == 1) { // of two that say the same nobody can tell which one went
            char other[40], its[80];
            for (int i = 0; i < l->n; i++) if (i != at && str_eq(l->v[i].value, l->v[at].value) && str_eq(l->v[i].label, l->v[at].label) && nth_entry(card, kind, i, other, its)) touch_(&s.mine, c->jid, other, its, NULL);
            free(l->v[at].label); free(l->v[at].value); vec_del(l, at); touch_(&s.mine, c->jid, top, key, NULL); break; }
        if (how == 2) { set_str(&l->v[at].label, LABELS[roll(kind == 1 ? 7 : 4)]); touch_(&s.mine, c->jid, top, key, "label contexts features service"); break; }
        set_str(&l->v[at].value, value);
        touch_(&s.mine, c->jid, top, key, str_eq(top, "addresses") ? KINDS[2].text : str_eq(top, "phones") ? "number" : str_eq(top, "emails") ? "address" : "uri");
    }
    }
    for (int k_ = 0; k_ < 4; k_++) for (int i = 0; i < list_of(t, k_)->n; i++) str_line(k_ == 2 ? NULL : list_of(t, k_)->v[i].value);
    const bool twice = !roll(4) && !str_eq(story_of, "star"); // two changes in one deed, before either has gone out
    if (twice) {
        Contact *half = kind_contact.copy(c);
        half->favorite = t->favorite = !c->favorite;
        touch_(&s.mine, c->jid, "keywords", "favorite", NULL);
        t->id = c->id;
        act_group_begin();
        contact_save(half);
        kind_contact.free(half);
        contact_save(t);
        act_group_end("Two in one");
    } else contact_save(t);
    c = contact_get(t->id);
    if (removed) set_str(&t->company, contact_get(t->id)->company); // a second one is shown now
    char jid[12];
    snprintf(jid, sizeof jid, "%s", contact_get(t->id)->jid);
    step_done(&s, t, jid);
    free(text);
    arena_free(&a);
}
static void group_edit(void) {
    Contact *g = somebody(true), *c = somebody(false);
    if (!g || !c) return;
    story_of = "group";
    Step s = step_begin();
    Contact *t = kind_contact.copy(g);
    bool in = ints_has(t->members.v, t->members.n, c->id);
    if (in) { for (int i = t->members.n; i-- > 0;) if (t->members.v[i] == c->id) vec_del(&t->members, i); } else vec_push(&t->members, c->id);
    char *text = card_told("ContactCard", c->jid);
    Arena a = {0};
    touch_(&s.mine, g->jid, "members", json_str(read_json(&a, text), "uid"), NULL);
    arena_free(&a);
    free(text);
    contact_save(t);
    kind_contact.free(t);
    step_done(&s, NULL, NULL);
}
static void gone_too(Step *s, const Contact *c) { // from every group as well
    touch_(&s->mine, c->jid, "gone", NULL, NULL);
    char *text = card_told("ContactCard", c->jid);
    Arena a = {0};
    for (int i = 0; i < server.n; i++) touch_(&s->mine, server.v[i].jid, "members", json_str(read_json(&a, text), "uid"), NULL);
    arena_free(&a);
    free(text);
}
static void deletion(void) {
    Contact *c = somebody(!roll(4));
    if (!c) return;
    story_of = "deletion";
    Step s = step_begin();
    gone_too(&s, c);
    contact_delete(c->id);
    step_done(&s, NULL, NULL);
}
static void ics_escape_(Buf *b, const char *s) { for (; s && *s; s++) { if (strchr("\\,;", *s)) buf_ch(b, '\\'); buf_ch(b, *s); } }
static void esc_path(Buf *b, const char *s) { for (; *s; s++) buf_str(b, *s == '~' ? "~0" : *s == '/' ? "~1" : (char[]){*s, 0}); }
static bool phone_same(const char *a, const char *b) { return str_eq(a, b); }
static void merging(void) {
    Contact *a = somebody(false), *b = somebody(false);
    if (!a || !b || a == b) return;
    story_of = "merge";
    Step s = step_begin();
    gone_too(&s, b);
    static const char *const ALL[] = {"name", "emails", "phones", "addresses", "links", "onlineServices", "organizations", "titles", "nicknames", "notes", "anniversaries", "personalInfo", "cryptoKeys", "keywords", "relatedTo", "language"};
    for (int i = 0; i < COUNT(ALL); i++) touch_(&s.mine, a->jid, ALL[i], NULL, NULL); // only new entries
    Arena ar = {0};
    char *text = card_told("ContactCard", a->jid), *other = card_told("ContactCard", b->jid);
    const Json *card = read_json(&ar, text), *o = read_json(&ar, other);
    for (const Json *x = json_get(card, "name")->child; x; x = x->next) touch_(&s.mine, a->jid, "name", x->key, NULL);
    if (shown_key(card, "notes", "note")) touch_(&s.mine, a->jid, "notes", shown_key(card, "notes", "note"), "note");
    Contact *t = kind_contact.copy(a); // as contacts_merged does it, in short
    for (int k = 0; k < 4; k++) for (int i = 0; i < list_of(b, k)->n; i++) {
        const Field *f = &list_of(b, k)->v[i];
        bool have = false;
        for (int j = 0; j < list_of(t, k)->n; j++) have |= phone_same(list_of(t, k)->v[j].value, f->value);
        if (!have) vec_push(list_of(t, k), ((Field){xstrdup(f->label), xstrdup(f->value)}));
    }
    if ((!t->company || !*t->company) && b->company) set_str(&t->company, b->company);
    if ((!t->title || !*t->title) && b->title) set_str(&t->title, b->title);
    if ((!t->nickname || !*t->nickname) && b->nickname) set_str(&t->nickname, b->nickname);
    if (!t->birthday) t->birthday = b->birthday;
    t->favorite |= b->favorite;
    char note[300];
    snprintf(note, sizeof note, "%s%s%s, %s", t->notes ? t->notes : "", t->notes && *t->notes ? "\n" : "", b->name, b->notes ? b->notes : "");
    set_str(&t->notes, note);
    char jid[12], gone[12];
    snprintf(jid, sizeof jid, "%s", a->jid); snprintf(gone, sizeof gone, "%s", b->jid);
    contact_merge(t, (int[]){b->id}, 1);
    const bool on = !offline;
    step_done(&s, t, jid);
    // Every entry that is not shown has come along
    static const char *const HIDDEN[] = {"personalInfo", "cryptoKeys", "relatedTo", "language"};
    const Card *now = on ? card_in(&server, jid) : NULL;
    for (int i = 0; now && i < COUNT(HIDDEN); i++) {
        const Json *his = json_get(o, HIDDEN[i]), *mine = json_get(read_json(&ar, now->json), HIDDEN[i]);
        for (const Json *e = his ? his->type == J_OBJ ? his->child : his : NULL; e; e = his->type == J_OBJ ? e->next : NULL) {
            char *x = text_json(e);
            bool there_ = json_get(card, HIDDEN[i]) && his->type != J_OBJ;
            for (const Json *y = mine ? mine->type == J_OBJ ? mine->child : mine : NULL; y && !there_; y = mine->type == J_OBJ ? y->next : NULL) { char *z = text_json(y); there_ = str_eq(x, z); free(z); }
            if (!there_) say_wrong("something of the other one is lost", x, now->json);
            free(x);
        }
    }
    if (on && card_in(&server, gone)) say_wrong("the other one is still there", gone, NULL);
    free(text); free(other);
    arena_free(&ar);
}
static void bringing(void) { // a file with somebody who is known
    Contact *c = somebody(false);
    if (!c || !c->emails.n) return;
    story_of = "import";
    Step s = step_begin();
    Buf b = {0};
    char err[256], jid[12];
    snprintf(jid, sizeof jid, "%s", c->jid);
    int id = c->id, before = contact_count();
    buf_str(&b, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:");
    ics_escape_(&b, c->name);
    buf_fmt(&b, "\r\nEMAIL:%s\r\nTEL;TYPE=WORK:+4420%06d\r\nEND:VCARD\r\n", c->emails.v[0].value, ++serial);
    touch_(&s.mine, jid, "phones", NULL, NULL);
    Contact *t = kind_contact.copy(c);
    char tel[20];
    snprintf(tel, sizeof tel, "+4420%06d", serial);
    vec_push(&t->phones, ((Field){xstrdup("work"), xstrdup(tel)}));
    CHECK(contacts_import_text(b.p, b.n, err));
    if (contact_count() != before) { say_wrong("somebody known came in as somebody new", b.p, NULL); kind_contact.free(t); t = NULL; }
    if (t) t->id = id;
    buf_free(&b);
    step_done(&s, t, jid);
}
static void other_computer(void) {
    if (!server.n) return;
    const Card *c = &server.v[roll((u32)server.n)];
    char jid[12], patch[400], key[20];
    memcpy(jid, c->jid, 12);
    Arena a = {0};
    const Json *card = read_json(&a, c->json);
    clock_++;
    snprintf(key, sizeof key, "o%d", ++serial);
    const bool phones = json_get(card, "phones"), notes = json_get(card, "notes");
    const char *k = first_key(card, "emails", NULL), *p = first_key(card, "phones", NULL), *n = shown_key(card, "notes", "note");
    Buf esc = {0};
    #define ESC(x) (esc.n = 0, buf_str(&esc, ""), esc_path(&esc, x), esc.p)
    switch (roll(7)) {
    case 6: touch_(&theirs, "", "gone", c->uid, NULL); card_out(&server, jid); if (!offline) sync_up(); goto out;
    case 0: snprintf(patch, sizeof patch, phones ? "{\"phones/%s\":{\"number\":\"+1212%d\",\"pref\":2}}" : "{\"phones\":{\"%s\":{\"number\":\"+1212%d\",\"pref\":2}}}", key, serial); touch_(&theirs, jid, "phones", key, NULL); break;
    case 1: if (!n) { snprintf(patch, sizeof patch, notes ? "{\"notes/%s\":{\"note\":\"theirs %d\"}}" : "{\"notes\":{\"%s\":{\"note\":\"theirs %d\"}}}", key, serial); touch_(&theirs, jid, "notes", key, NULL); }
        else { snprintf(patch, sizeof patch, "{\"notes/%s/note\":\"theirs %d\"}", ESC(n), serial); touch_(&theirs, jid, "notes", n, "note"); } break;
    case 2: if (!k) goto out; snprintf(patch, sizeof patch, "{\"emails/%s\":null}", ESC(k)); touch_(&theirs, jid, "emails", k, NULL); break;
    case 3: if (!p) goto out; snprintf(patch, sizeof patch, "{\"phones/%s/label\":\"theirs %d\"}", ESC(p), serial); touch_(&theirs, jid, "phones", p, "label"); break;
    case 4: if (!p) goto out; snprintf(patch, sizeof patch, "{\"phones/%s/number\":\"+33%d\"}", ESC(p), serial); touch_(&theirs, jid, "phones", p, "number"); break;
    default: snprintf(patch, sizeof patch, "{\"language\":\"x%d\"}", serial); touch_(&theirs, jid, "language", NULL, NULL);
    }
    if (!server_patch(jid, patch)) say_wrong("the test itself", patch, c->json);
    if (!offline) sync_up();
out:
    buf_free(&esc);
    arena_free(&a);
}
static void same_place(void) { // the other computer writes over what was changed here a moment ago: Undo leaves that
    if (offline || !past.n || !past.v[past.n - 1].mine.n) return;
    const Step *s = &past.v[past.n - 1];
    const Touch t = s->mine.v[roll((u32)s->mine.n)];
    const Card *c = card_in(&server, t.jid);
    if (!c || !*t.key || !strcmp(t.top, "members") || strchr(t.props, ' ') || !*t.props || str_eq(t.props, "date")) return;
    Arena a = {0};
    if (json_str(json_get(json_get(read_json(&a, c->json), t.top), t.key), t.props)) {
        Buf patch = {0};
        clock_++;
        buf_fmt(&patch, "{\"%s/", t.top); esc_path(&patch, t.key); buf_fmt(&patch, "/%s\":\"theirs %d\"}", t.props, ++serial);
        if (!server_patch(t.jid, patch.p)) say_wrong("the test itself", patch.p, c->json);
        touch_(&theirs, t.jid, t.top, t.key, t.props);
        sync_up();
        buf_free(&patch);
    }
    arena_free(&a);
}
static void back_or_again(bool back) {
    typeof(past) *from = back ? &past : (void *)&future, *to = back ? (void *)&future : &past;
    if (offline || !from->n) return;
    story_of = back ? "undo" : "redo";
    Step s = from->v[--from->n];
    Cards now = {0};
    cards_copy(&now, &server);
    int dead = 0; // deleted there since: they stay so (869)
    if (s.offline) { cards_clear(&now); step_free(&s); steps_clear(&past); steps_clear(&future); while (act_undo(NULL, 0)) {} ops_go(); return; } // done without a line: what was where then is not known here
    CHECK(back ? act_undo(NULL, 0) : act_redo(NULL, 0));
    ops_go();
    const Cards *want = back ? &s.before : &s.after;
    bool nobody = false; // whom they go into has been deleted by another computer: then what they hold would go nowhere, and nothing of it is done
    for (int i = 0; i < want->n && !back && str_starts(act_last(), "Merged"); i++) {
        const Card *then = NULL;
        bool here = false;
        for (int k = 0; k < s.before.n; k++) if (str_eq(s.before.v[k].uid, want->v[i].uid)) then = &s.before.v[k];
        for (int k = 0; k < now.n; k++) here |= str_eq(now.v[k].uid, want->v[i].uid);
        nobody |= then && !here && !str_eq(then->json, want->v[i].json) && !strstr(then->json, "\"kind\":\"group\"");
    }
    if (nobody) {
        for (int i = 0; i < now.n; i++) { const Card *is = card_in(&server, now.v[i].jid); if (!is || !str_eq(is->json, now.v[i].json)) say_wrong("he goes into nobody, and something was done", now.v[i].json, is ? is->json : NULL); }
        if (server.n != now.n) say_wrong("he goes into nobody, and there are more than before", NULL, NULL);
        cards_clear(&now);
        vec_push(to, s);
        return;
    }
    // All cards of that time are there again, under their uids, but for what the other computer has written since
    Arena a = {0};
    for (int i = 0; i < want->n; i++) {
        const char *uid = want->v[i].uid;
        const Card *is = NULL;
        for (int k = 0; k < server.n && !is; k++) if (str_eq(server.v[k].uid, uid)) is = &server.v[k];
        bool gone = false;
        for (int k = 0; k < theirs.n; k++) gone |= !strcmp(theirs.v[k].top, "gone") && theirs.v[k].at > s.at && !strcmp(theirs.v[k].key, uid);
        if (gone && !is) { dead++; continue; }
        if (!is) { say_wrong("a card has not come back", want->v[i].json, NULL); continue; }
        Touches t = {0}; // a card that was made anew has another id
        for (int k = 0; k < theirs.n; k++) if (theirs.v[k].at > s.at) { Touch x = theirs.v[k]; const Card *c = card_in(&now, x.jid); if (!c || str_eq(c->uid, uid)) memcpy(x.jid, is->jid, 12), vec_push(&t, x); }
        const Cards *over = back ? &s.after : &s.before;
        step_from = step_other = NULL;
        for (int k = 0; k < now.n; k++) if (str_eq(now.v[k].uid, uid)) step_from = now.v[k].json;
        for (int k = 0; k < over->n; k++) if (str_eq(over->v[k].uid, uid)) step_other = over->v[k].json;
        only_there(back ? "after undo" : "after redo", is->jid, want->v[i].json, is->json, &t, 0, true);
        step_from = step_other = NULL;
        // and what that computer has written still stands there
        const Card *was = NULL;
        for (int k = 0; k < now.n; k++) if (str_eq(now.v[k].uid, uid)) was = &now.v[k];
        Leaves old = leaves(was ? was->json : NULL), new = leaves(is->json);
        for (int k = 0; k < old.n; k++) if (touched(&t, 0, is->jid, old.v[k].path, false, true) && !strstr(old.v[k].path, "language") && !str_eq(leaf(&new, old.v[k].path), old.v[k].value) && strstr(old.v[k].value, "theirs")) say_wrong("what the other computer wrote was taken back", old.v[k].value, is->json);
        leaves_free(&old); leaves_free(&new);
        vec_free(&t);
    }
    // Done again, a merge takes the other one away, but not when somebody has written into its card since: that would be lost (961). Then it stands beside, and only then (1106). Which those
    // are follows from what stood at the server just before this step, and not from what the program has left there
    int kept = 0;
    for (int i = 0; i < now.n && !back; i++) {
        bool in_it = false, written = false, is = false;
        for (int k = 0; k < want->n; k++) in_it |= str_eq(want->v[k].uid, now.v[i].uid);
        const Card *was = NULL;
        for (int k = 0; k < s.before.n && !in_it; k++) if (str_eq(s.before.v[k].uid, now.v[i].uid)) was = &s.before.v[k]; // what went into the other one
        Leaves old = leaves(was ? was->json : NULL), new = leaves(now.v[i].json);
        const bool merged = str_starts(act_last(), "Merged"); // who is deleted for good is deleted as he is
        for (int k = 0; was && merged && k < new.n; k++) written |= !str_eq(leaf(&old, new.v[k].path), new.v[k].value); // Undo has made it anew just as it was: what is different now another computer has written
        written |= !in_it && !was; // one who stayed beside in a step before this one is no matter of this step: he stays too
        for (int k = 0; k < server.n; k++) is |= str_eq(server.v[k].uid, now.v[i].uid);
        if (written && !is) say_wrong("somebody else has written into this card, and it is gone", now.v[i].json, NULL);
        kept += written;
        leaves_free(&old); leaves_free(&new);
    }
    if (server.n != want->n - dead + kept) say_wrong("so many cards should not be there", NULL, NULL);
    arena_free(&a);
    cards_clear(&now);
    vec_push(to, s);
}
static void line_back(void) { // what was done here without a line, and what the other computer did meanwhile, are both there
    story_of = "the line is back";
    offline = false;
    ops_go();
}
static void tell_story(u64 seed) {
    story_seed = seed;
    luck = seed * 0x9E3779B97F4A7C15u + 1;
    serial = jids = n_made = 0; offline = false; clock_ = 0;
    mail_init(false); model_account(1, "me@post.example");
    object_there = card_told;
    cards_clear(&server); cards_clear(&store); steps_clear(&past); steps_clear(&future); vec_free(&theirs); ops_clear();
    for (int i = 0; i < 4; i++) { char jid[12], *t = random_card(i == 3); snprintf(jid, sizeof jid, "c%d", ++jids); card_put(&server, jid, t); free(t); }
    sync_up();
    if (getenv("TALE")) for (int i = 0; i < server.n; i++) printf("   %s %s\n", server.v[i].jid, server.v[i].json);
    for (story_step = 0; story_step < 14; story_step++) {
        const u32 r = roll(100);
        if (r < 40) person_edits();
        else if (r < 47) group_edit();
        else if (r < 53) deletion();
        else if (r < 58) merging();
        else if (r < 63) bringing();
        else if (r < 71) other_computer();
        else if (r < 75) same_place();
        else if (r < 88) back_or_again(true);
        else if (r < 95) back_or_again(false);
        else if (!offline) offline = true;
        else line_back();
        if (!getenv("TALE")) continue; // what stands at the server after each step
        printf("-- %d %s%s, %d to be undone, the last: %s\n", story_step, r >= 95 ? offline ? "the line goes" : "the line is back" : story_of, offline ? ", offline" : "", past.n, act_last() ? act_last() : "");
        for (int i = 0; i < server.n; i++) printf("   %s %.*s\n", server.v[i].jid, atoi(getenv("TALE")) > 1 ? atoi(getenv("TALE")) : 160, server.v[i].json);
    }
    if (offline) line_back();
    mail_shutdown();
}
// Two computers without a line, and one of them is a telephone that writes a card anew: every entry has another name in it afterwards, "k2" is what "k3" was. What each has done to
// a line is done to that line, and no other one goes (864, 865)
static void lines_apart(u64 seed) {
    enum { MOST = 5 };
    static const struct { const char *top, *prop; int list; } OF[] = {{"emails", "address", 0}, {"phones", "number", 1}, {"links", "uri", 3}, {"onlineServices", "uri", 3}};
    story_seed = seed, story_of = "two without a line", story_step = 0;
    luck = seed * 0x9E3779B97F4A7C15u + 1;
    serial = jids = n_made = 0, offline = true;
    mail_init(false); model_account(1, "me@post.example");
    object_there = card_told;
    cards_clear(&server); cards_clear(&store); ops_clear();
    const int kind = (int)roll(COUNT(OF)), n = 1 + (int)roll(MOST), style = (int)roll(3);
    char mine[MOST][24], was[MOST][24], theirs_[MOST][24]; // what each has made of it, "": taken away
    Buf b = {0};
    #define LINES(of, key) do { b.n = 0; buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"u1\",\"name\":{\"full\":\"N\"},\"%s\":{", OF[kind].top); int k_ = 0; \
        for (int i = 0; i < n; i++) if (*of[i]) { char name[24]; snprintf(name, sizeof name, key, ++k_); buf_fmt(&b, "%s\"%s\":{\"%s\":\"%s\",\"contexts\":{\"work\":true},\"pref\":%d}", k_ > 1 ? "," : "", name, OF[kind].prop, of[i], i + 1); } \
        buf_str(&b, "}}"); } while (0)
    for (int i = 0; i < n; i++) snprintf(was[i], 24, "+3222000%d", i), memcpy(mine[i], was[i], 24), memcpy(theirs_[i], was[i], 24);
    LINES(was, "k%d");
    card_put(&server, "c1", b.p);
    sync_up();
    for (int turn = 0; turn < 1 + (int)roll(2); turn++) { // here, in one deed or in two
        Contact *t = kind_contact.copy(contact_at(0));
        typeof(t->emails) *l = list_of(t, OF[kind].list);
        for (int i = 0; i < n; i++) for (int k = 0; k < l->n; k++) {
            if (!*mine[i] || !str_eq(l->v[k].value, mine[i])) continue;
            const u32 r = roll(6);
            if (!r) { free(l->v[k].label); free(l->v[k].value); vec_del(l, k); *mine[i] = 0; break; }
            if (r == 1) { snprintf(mine[i], 24, "+99532%d%d", turn & 1, i & 7); set_str(&l->v[k].value, mine[i]); break; }
            if (r == 2) { set_str(&l->v[k].label, roll(2) ? "home" : "Boat"); break; }
        }
        contact_save(t);
        kind_contact.free(t);
    }
    for (int i = 0; i < n; i++) { const u32 r = roll(5); if (!r) *theirs_[i] = 0; else if (r == 1) snprintf(theirs_[i], 24, "+4470000%d", i); }
    if (style == 0) LINES(theirs_, "k%d"); else if (style == 1) LINES(theirs_, "other-%d"); // and with 2 the names stay
    else {
        LINES(was, "k%d");
        Arena a = {0};
        Json *o = read_json(&a, b.p);
        for (int i = 0; i < n; i++) {
            char path[60], to[40];
            snprintf(path, sizeof path, *theirs_[i] ? "%s/k%d/%s" : "%s/k%d", OF[kind].top, i + 1, OF[kind].prop); snprintf(to, sizeof to, "\"%.23s\"", theirs_[i]);
            if (!str_eq(was[i], theirs_[i])) CHECK(set_path(&a, o, path, read_json(&a, *theirs_[i] ? to : "null")));
        }
        char *t = text_json(o);
        b.n = 0, buf_str(&b, t);
        free(t);
        arena_free(&a);
    }
    card_put(&server, "c1", b.p);
    offline = false;
    ops_go();
    const char *now = card_in(&server, "c1")->json;
    char q[40];
    #define STANDS(s) (snprintf(q, sizeof q, "\"%.23s\"", s), strstr(now, q) != NULL)
    int most = 0, there = 0;
    for (int i = 0; i < n; i++) {
        const bool i_did = !str_eq(mine[i], was[i]), they_did = !str_eq(theirs_[i], was[i]);
        if (i_did && *mine[i] && !STANDS(mine[i])) say_wrong("what was written here is lost", mine[i], now);
        if ((i_did || they_did) && STANDS(was[i])) say_wrong("what was changed or taken away is there", was[i], now);
        if (!i_did && *theirs_[i] && !STANDS(theirs_[i])) say_wrong("a line that nobody has touched here is gone", theirs_[i], now);
        most += (*mine[i] && i_did) || (*theirs_[i] && (they_did || !i_did));
        most += i_did && *mine[i] && they_did && *theirs_[i]; // both have written: one or two
    }
    char prop[30];
    snprintf(prop, sizeof prop, "\"%s\":", OF[kind].prop);
    for (const char *s = now; (s = strstr(s, prop)); s++) there++;
    if (there > most) say_wrong("a line is there twice, or one that is none", b.p, now);
    buf_free(&b);
    mail_shutdown();
}
// Two become one here without a line, or in Redo, and meanwhile another computer has deleted one of them, or written into it: whatever number somebody has not deleted himself is still there (960, 961)
static void merged_apart(u64 seed) {
    story_seed = seed, story_of = "merged without a line", story_step = 0;
    luck = seed * 0x9E3779B97F4A7C15u + 1;
    serial = n_made = 0, jids = 10, offline = false;
    mail_init(false); model_account(1, "me@post.example");
    object_there = card_told;
    cards_clear(&server); cards_clear(&store); ops_clear();
    const bool same = !roll(3), group = roll(2); // same: the two say the same, and nothing has to be written into the first one
    char b[400];
    for (int i = 0; i < 2; i++) { snprintf(b, sizeof b, "{\"@type\":\"Card\",\"uid\":\"u%d\",\"name\":{\"full\":\"Nino\"},\"phones\":{\"k1\":{\"number\":\"+99532000%d\"}}}", i, same ? 1 : i + 1); card_put(&server, i ? "c2" : "c1", b); }
    if (group) card_put(&server, "g", "{\"@type\":\"Card\",\"uid\":\"ug\",\"kind\":\"group\",\"name\":{\"full\":\"All\"},\"members\":{\"u1\":true}}");
    sync_up();
    const bool again = !roll(3);
    offline = !again;
    Contact *one = model_contact(1, "c1"), *his = model_contact(1, "c2"), *t = kind_contact.copy(one);
    contact_join(t, his);
    act_group_begin();
    if (group) { Contact *g = kind_contact.copy(model_contact(1, "g")); vec_push(&g->members, one->id); contact_save(g); kind_contact.free(g); }
    contact_merge(t, (int[]){his->id}, 1);
    act_group_end("Merged");
    kind_contact.free(t);
    if (again) { ops_go(); CHECK(act_undo(NULL, 0)); ops_go(); CHECK(server.n == 2 + group); offline = true; CHECK(act_redo(NULL, 0)); }
    int first = -1;
    for (int i = 0; i < ops.n; i++) if (str_eq(ops.v[i]->kind, "ContactCard") && first < 0) first = i;
    if (!same) CHECK(first >= 0 && ops.v[first]->type == OP_PUT && ops.v[first]->group && str_eq(real(ops.v[first]->jids[0]), "c1"));
    const char *jid = NULL; // he may have come back under another name
    for (int i = 0; i < server.n; i++) if (str_eq(server.v[i].uid, "u1")) jid = server.v[i].jid;
    const u32 what = same && again ? 1 + roll(2) : roll(4);
    char gone[12];
    snprintf(gone, sizeof gone, "%s", jid ? jid : "");
    if (what == 0) card_out(&server, "c1"); else if (what == 1) CHECK(server_patch(gone, "{\"phones/new\":{\"number\":\"+4412345\"}}")); else if (what == 2) CHECK(server_patch(gone, "{\"phones/k1/number\":\"+4412345\"}"));
    offline = false;
    ops_go();
    Buf all = {0};
    for (int i = 0; i < server.n; i++) buf_str(&all, server.v[i].json);
    const char *want[] = {what || same ? "+995320001" : NULL, same ? "+995320001" : "+995320002", what == 1 || what == 2 ? "+4412345" : NULL};
    for (int i = 0; i < 3; i++) if (want[i] && !(all.n && strstr(all.p, want[i]))) say_wrong("a number is nowhere any more", want[i], all.p);
    if (group && server.n < 2) say_wrong("only the group is left", all.p, NULL);
    if (what == 3 && server.n != 1 + group) say_wrong("they did not become one", all.p, NULL);
    buf_free(&all);
    mail_shutdown();
}
// Three become one, and that is taken back, but the server does not make one of them again: what was his stays with the one he was merged with (970)
static void merged_and_refused(void) {
    story_of = "a merge taken back, and refused";
    for (int way = 0; way < 4; way++) { // 0: all is well. 1, 2: this one is not made. 3: the three say the same, and nothing has to go out of the first one
        story_step = way;
        n_made = 0, jids = 10, offline = false;
        mail_init(false); model_account(1, "me@post.example");
        object_there = card_told;
        cards_clear(&server); cards_clear(&store); ops_clear();
        for (int i = 1; i <= 3; i++) {
            char b[300], jid[8];
            snprintf(jid, sizeof jid, "c%d", i), snprintf(b, sizeof b, "{\"@type\":\"Card\",\"uid\":\"u%d\",\"name\":{\"full\":\"Nino\"},\"phones\":{\"k1\":{\"number\":\"+99532000%d\"}}}", i, way == 3 ? 1 : i);
            card_put(&server, jid, b);
        }
        sync_up();
        Contact *t = kind_contact.copy(model_contact(1, "c1"));
        const int others[] = {model_contact(1, "c2")->id, model_contact(1, "c3")->id};
        for (int i = 0; i < 2; i++) contact_join(t, contact_get(others[i]));
        contact_merge(t, others, 2);
        kind_contact.free(t);
        ops_go();
        CHECK(server.n == 1);
        unmade = way == 1 ? "\"u2\"" : way == 2 ? "\"u3\"" : NULL;
        CHECK(act_undo(NULL, 0));
        for (int i = 0; i < ops.n; i++) CHECK(!str_eq(ops.v[i]->json, "{}"));
        ops_go();
        unmade = NULL;
        Buf all = {0};
        for (int i = 0; i < server.n; i++) buf_str(&all, server.v[i].json);
        for (int i = 1; i <= 3; i++) { char want[20]; snprintf(want, sizeof want, "+99532000%d", way == 3 ? 1 : i); if (!strstr(all.p, want)) say_wrong("a number is nowhere any more", want, all.p); }
        CHECK(server.n == (way % 3 ? 2 : 3));
        if (!way) CHECK(!strstr(card_in(&server, "c1")->json, "+995320002") && !strstr(card_in(&server, "c1")->json, "+995320003"));
        buf_free(&all);
        ops_clear();
        mail_shutdown();
    }
}
// The same for what a contact has one of here, though the card may have several, and for a birthday beside other days: what somebody else has written meanwhile and nobody here has seen is not
// taken away, a note stands under ours, and a wedding day stays one. Of a company, a job and a nickname the last word holds (967)
static void ones_apart(u64 seed) {
    static const struct { const char *top, *prop; } OF[] = {{"organizations", "name"}, {"titles", "name"}, {"nicknames", "name"}, {"notes", "note"}, {"anniversaries", NULL}};
    story_seed = seed, story_of = "one of each without a line", story_step = 0;
    luck = seed * 0x9E3779B97F4A7C15u + 1;
    serial = n_made = 0, jids = 10, offline = true;
    mail_init(false); model_account(1, "me@post.example");
    object_there = card_told;
    cards_clear(&server); cards_clear(&store); ops_clear();
    const int kind = (int)roll(COUNT(OF)), n = 1 + (int)roll(3), one = kind == 4 ? (int)roll((u32)n) : 0; // one: the entry that is shown here
    const bool days = kind == 4, gone = !roll(3);
    char was[4][90], now_[5][90];
    int from[5], k_ = 0;
    Buf b = {0};
    #define ENTRY(out, i, tag, month) (days ? snprintf(out, 90, "{\"kind\":\"%s\",\"date\":{\"year\":198%d,\"month\":%d,\"day\":7}}", (i) == one ? "birth" : "wedding", i, month) : snprintf(out, 90, "{\"%s\":\"%s%d\"}", OF[kind].prop, tag, i))
    #define ENTRIES(v, many) do { b.n = 0; buf_fmt(&b, "{\"@type\":\"Card\",\"uid\":\"u1\",\"name\":{\"full\":\"N\"},\"%s\":{", OF[kind].top); for (int i_ = 0; i_ < (many); i_++) buf_fmt(&b, "%s\"k%d\":%s", i_ ? "," : "", i_ + 1, v[i_]); buf_str(&b, "}}"); } while (0)
    for (int i = 0; i < n; i++) ENTRY(was[i], i, "was", 1);
    ENTRIES(was, n);
    card_put(&server, "c1", b.p);
    sync_up();
    Contact *t = kind_contact.copy(contact_at(0));
    if (days) t->birthday = gone ? 0 : 19550505; else set_str((char **[]){&t->company, &t->title, &t->nickname, &t->notes}[kind], gone ? "" : "mine");
    contact_save(t);
    kind_contact.free(t);
    if (roll(2)) { ENTRY(now_[k_], 8, "new", 3); from[k_++] = -1; } // there: one more, others changed or gone, and all of them under new names
    for (int i = 0; i < n; i++) { const u32 r = roll(4); if (!r) continue; if (r == 1) ENTRY(now_[k_], i, "theirs", 2); else memcpy(now_[k_], was[i], 90); from[k_++] = i; }
    ENTRIES(now_, k_);
    card_put(&server, "c1", b.p);
    offline = false;
    ops_go();
    const char *is = card_in(&server, "c1")->json;
    Arena a = {0};
    const Json *l = json_get(read_json(&a, is), OF[kind].top);
    for (int i = 0; i < k_; i++) {
        const bool untouched = from[i] >= 0 && str_eq(now_[i], was[from[i]]);
        if (from[i] == one && (untouched || days)) continue; // ours to change
        if (kind < 3 && !gone && !i) continue; // the last word
        const char *words = days ? NULL : json_str(read_json(&a, now_[i]), OF[kind].prop);
        bool there = kind == 3 && strstr(is, words);
        for (const Json *x = l ? l->child : NULL; x; x = x->next) { char *p = text_json(x), *q = text_json(read_json(&a, now_[i])); there |= str_eq(p, q); free(p); free(q); }
        if (!there) say_wrong("what somebody else wrote is gone", now_[i], is);
    }
    if (!gone && !strstr(is, days ? "1955" : "mine")) say_wrong("what was written here is gone", b.p, is);
    if (gone) for (int i = 0; i < k_; i++) if (from[i] == one && str_eq(now_[i], was[one]) && strstr(is, was[one])) say_wrong("what was taken away is there", now_[i], is);
    arena_free(&a);
    buf_free(&b);
    mail_shutdown();
}
// A group and its people in a file, and some of them are known in another account: whoever is in the group is in one of this name afterwards (964)
static void two_accounts(void) {
    story_of = "a group of two accounts";
    mail_init(false); model_account(1, "me@post.example"); model_account(2, "me@work.example");
    object_there = NULL;
    Contact *known = model_contact(2, "w1");
    known->name = xstrdup("Ana Lomidze");
    vec_push(&known->emails, ((Field){xstrdup("work"), xstrdup("ana@x.example")}));
    model_changed(CH_CONTACTS);
    char err[256];
    static const char S[] = "BEGIN:VCARD\nVERSION:3.0\nFN:Ana Lomidze\nEMAIL:ana@x.example\nUID:1\nEND:VCARD\nBEGIN:VCARD\nVERSION:3.0\nFN:Gio\nEMAIL:gio@x.example\nUID:2\nEND:VCARD\n"
        "BEGIN:VCARD\nVERSION:3.0\nFN:Choir\nX-ADDRESSBOOKSERVER-KIND:group\nX-ADDRESSBOOKSERVER-MEMBER:urn:uuid:1\nX-ADDRESSBOOKSERVER-MEMBER:urn:uuid:2\nEND:VCARD\n";
    for (int again = 0; again < 2; again++) {
        CHECK(contacts_import_text(S, sizeof S - 1, err));
        int in = 0, groups = 0;
        for (int i = 0; i < contact_count(); i++) {
            const Contact *g = contact_at(i);
            groups += g->is_group;
            for (int k = 0; k < g->members.n; k++) in += contact_get(g->members.v[k]) && contact_get(g->members.v[k])->account == g->account;
        }
        CHECK(in == 2 && groups == 2 && contact_count() == 4);
    }
    // The same file, and it is said that it goes into the first account: then nobody of the second is meant, and that one hears nothing of it. The group is whole there, with an Ana of its own
    act_undo(NULL, 0);
    ops_clear();
    contacts_import_into(1);
    for (int again = 0; again < 2; again++) {
        CHECK(contacts_import_text(S, sizeof S - 1, err));
        int in = 0, groups = 0, second = 0;
        for (int i = 0; i < contact_count(); i++) {
            const Contact *g = contact_at(i);
            groups += g->is_group, second += g->account == 2;
            for (int k = 0; k < g->members.n; k++) in += contact_get(g->members.v[k]) && contact_get(g->members.v[k])->account == 1;
        }
        CHECK((in == 2 && groups == 1 && second == 1 && contact_count() == 4) || (printf("    %d in %d groups, %d of the second account, %d in all\n", in, groups, second, contact_count()), false));
        for (int i = 0; i < ops.n; i++) CHECK(ops.v[i]->account == 1);
    }
    contacts_import_into(0);
    act_undo(NULL, 0), ops_clear();
    CHECK(contact_count() == 1 && contacts_import_text(S, sizeof S - 1, err) && contact_count() == 4);
    // One is known and gets a number, one is new: taking that back deletes and changes, and is no merge (960)
    static const char T[] = "BEGIN:VCARD\nVERSION:3.0\nFN:Ana Lomidze\nEMAIL:ana@x.example\nTEL:+995599123456\nEND:VCARD\nBEGIN:VCARD\nVERSION:3.0\nFN:Lali\nEND:VCARD\n";
    CHECK(contacts_import_text(T, sizeof T - 1, err) && contact_count() == 5);
    ops_clear();
    CHECK(act_undo(NULL, 0) && contact_count() == 4 && ops.n == 2);
    for (int i = 0; i < ops.n; i++) CHECK(!ops.v[i]->group && (ops.v[i]->type != OP_DEL || !ops.v[i]->json));
    ops_clear();
    // The server of the first account keeps no contacts: somebody new goes to the other one (968)
    CHECK(contacts_account() == 1);
    account_get(1)->state = ACC_OK, account_get(2)->can_contacts = true;
    CHECK(contacts_import_text(T, sizeof T - 1, err) && ops.n == 2 && ops.v[0]->account == 2 && ops.v[1]->account == 2);
    account_get(1)->can_contacts = true;
    CHECK(contacts_account() == 1);
    // No server here keeps any: nothing is taken in that would be lost, and it is said (1119). One that has not said yet what it can counts as one that does
    CHECK(contacts_kept());
    account_get(1)->can_contacts = account_get(2)->can_contacts = false, account_get(2)->state = ACC_OK;
    const int had = contact_count();
    ops_clear();
    CHECK(!contacts_kept() && !calendars_kept() && !contacts_import_text(T, sizeof T - 1, err) && strstr(err, "keeps no contacts") && contact_count() == had && !ops.n);
    account_get(2)->can_calendar = true;
    CHECK(calendars_kept() && !contacts_kept());
    account_get(1)->state = ACC_OFFLINE, account_get(1)->can_send_later = account_get(1)->can_sieve = account_get(1)->can_vacation = false;
    CHECK(contacts_kept());
    ops_clear();
    mail_shutdown();
}
// The group calls somebody "urn:uuid:X", and his card says X: he can be taken out (962)
static const char *called_x(int id) { (void)id; return "x-1"; }
static void called_otherwise(void) {
    Contact from = {.is_group = true}, to = {.is_group = true};
    vec_push(&from.members, 1);
    char *p = contact_patch_json("{\"kind\":\"group\",\"members\":{\"urn:uuid:X-1\":true}}", &from, &to, called_x);
    CHECK(str_eq(p, "{\"members/urn:uuid:X-1\":null}"));
    free(p);
    vec_free(&from.members);
}
int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    loop_init();
    const char *many = getenv("STORIES"), *seed = getenv("SEED");
    const double t = now_s();
    const u64 from = seed ? strtoull(seed, NULL, 10) : 1, n = many ? strtoull(many, NULL, 10) : 2000;
    for (u64 i = 0; i < n; i++) tell_story(from + i), lines_apart(from + i), merged_apart(from + i), ones_apart(from + i);
    two_accounts(); called_otherwise(); merged_and_refused();
    printf("%llu stories in %.1f s, %d bad\n", (unsigned long long)n, now_s() - t, bad);
    return bad != 0;
}
