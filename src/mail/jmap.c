// The engine as the model calls it, on the interface thread; what comes back
// from the other threads; and the accounts' beginning and end.
#include "mail/draft_json.h"
#include "mail/jmap_ops.h"
#include "mail/parts.h"
#include "crypto/crypto.h"
#include "draw/image.h"
#include "sys/sys.h"
#include <math.h>
#include <unistd.h>

static Vec(Acc *) accs;
static u64 last_gen, last_uid;
static int next_id = 1;
static Db *local; // engine_save_blob
static bool started;

// ── Lists and sets of strings ───────────────────────────────────
void jmap_strs_add(Strs *s, const char *x) { vec_push(s, xstrdup(x)); }
bool jmap_strs_has(const Strs *s, const char *x) {
    for (int i = 0; i < s->n; i++) if (str_eq(s->v[i], x)) return true;
    return false;
}
void jmap_strs_free(Strs *s) {
    for (int i = 0; i < s->n; i++) free(s->v[i]);
    vec_free(s);
}
static char tomb[1]; // stands where something was removed
static u32 set_slot(const Set *s, const char *x) {
    u32 i = (u32)hash_str(x) & (s->cap - 1);
    while (s->v[i] && (s->v[i] == tomb || strcmp(s->v[i], x))) i = (i + 1) & (s->cap - 1);
    return i;
}
bool jmap_set_has(const Set *s, const char *x) { return s->cap && x && s->v[set_slot(s, x)]; }
bool jmap_set_add(Set *s, const char *x) {
    if (jmap_set_has(s, x)) return false;
    if ((s->used + 1) * 4 > s->cap * 3) {
        Set old = *s;
        *s = (Set){.cap = MAX(64, (u32)old.n * 4 > old.cap ? old.cap * 2 : old.cap)};
        s->v = xcalloc(s->cap, sizeof *s->v);
        for (u32 i = 0; i < old.cap; i++) if (old.v[i] && old.v[i] != tomb) { s->v[set_slot(s, old.v[i])] = old.v[i]; s->used++; s->n++; }
        free(old.v);
    }
    s->v[set_slot(s, x)] = xstrdup(x);
    s->used++;
    s->n++;
    return true;
}
bool jmap_set_del(Set *s, const char *x) {
    if (!jmap_set_has(s, x)) return false;
    u32 i = set_slot(s, x);
    free(s->v[i]);
    s->v[i] = tomb;
    s->n--;
    return true;
}
bool jmap_set_at_any(const Set *s) { return s->n > 0; }
const char *jmap_set_at(const Set *s, u32 i) { return s->v[i] == tomb ? NULL : s->v[i]; }
void jmap_set_free(Set *s) {
    for (u32 i = 0; i < s->cap; i++) if (s->v[i] != tomb) free(s->v[i]);
    free(s->v);
    *s = (Set){0};
}

const char *jmap_map_get(const Set *m, const char *key) { return jmap_set_has(m, key) ? m->v[set_slot(m, key)] + strlen(key) + 1 : NULL; }
void jmap_map_put(Set *m, const char *key, const char *value) {
    jmap_set_add(m, key);
    char **s = &m->v[set_slot(m, key)];
    size_t k = strlen(key) + 1, n = strlen(value) + 1;
    *s = xrealloc(*s, k + n);
    memcpy(*s + k, value, n);
}

// ── Accounts, as found by posts and calls ───────────────────────
static Acc *acc_of(int id) {
    for (int i = 0; i < accs.n; i++) if (accs.v[i]->id == id) return accs.v[i];
    return NULL;
}
static Acc *acc_heir(u64 gen) { // the one that has taken it over
    for (int i = 0; i < accs.n; i++) {
        if (accs.v[i]->gen == gen) return accs.v[i];
        for (int k = 0; k < accs.v[i]->gens.n; k++) if (accs.v[i]->gens.v[k] == gen) return accs.v[i];
    }
    return NULL;
}
static Acc *acc_gen(u64 gen) {
    for (int i = 0; i < accs.n; i++) if (accs.v[i]->gen == gen) return accs.v[i];
    return NULL;
}
void jmap_acc_client(Acc *a, HttpClient *h, bool add) {
    pthread_mutex_lock(&a->mu);
    if (add) vec_push(&a->clients, h);
    else for (int i = 0; i < a->clients.n; i++) if (a->clients.v[i] == h) { vec_del(&a->clients, i); break; }
    pthread_mutex_unlock(&a->mu);
}
Session *jmap_acc_session(Acc *a) {
    pthread_mutex_lock(&a->mu);
    Session *s = jmap_session_ref(a->ses);
    pthread_mutex_unlock(&a->mu);
    return s;
}
char *jmap_ref_find(Acc *a, const char *ref) {
    if (!ref || *ref != '#') return ref ? xstrdup(ref) : NULL;
    const char *is = ref;
    char *out = NULL;
    pthread_mutex_lock(&a->mu);
    for (int far = 0; is && *is == '#' && far < 8; far++) { // "#17" may have become "#25": the same draft, saved by a later run
        const char *next = NULL;
        for (int i = a->refs.n; i-- > 0 && !next;) if (str_eq(a->refs.v[i].ref, is)) next = a->refs.v[i].jid;
        is = next;
    }
    if (is && *is != '#') out = xstrdup(is);
    pthread_mutex_unlock(&a->mu);
    return out;
}
static void ref_key(int account, const char *ref, char out[80]) { snprintf(out, 80, "op-ref/%d/%.40s", account, ref); }
static bool ref_lasts(const char *ref) { // "#17", "#draft17"; not "#inbox", which every run finds out itself
    const char *n = ref + (str_starts(ref, "#draft") ? 6 : 1);
    return *n && !n[strspn(n, "0123456789")];
}
void jmap_ref_set(Acc *a, const char *ref, const char *jid) { // jid NULL: forget it
    pthread_mutex_lock(&a->mu);
    for (int i = a->refs.n; i-- > 0;)
        if (str_eq(a->refs.v[i].ref, ref)) { free(a->refs.v[i].ref); free(a->refs.v[i].jid); vec_del(&a->refs, i); }
    if (jid) vec_push(&a->refs, ((Ref){xstrdup(ref), xstrdup(jid)}));
    pthread_mutex_unlock(&a->mu);
    if (!ref_lasts(ref)) return;
    char key[80];
    ref_key(a->id, ref, key);
    if (!jid) { jmap_db_del(jmap_ops_db(), key); return; }
    Buf b = {0};
    buf_fmt(&b, "%lld %s", (long long)time(NULL), jid);
    jmap_db_put(jmap_ops_db(), key, b.p, b.n); // goes to the disk with the next op that is written or forgotten
    buf_free(&b);
}

void jmap_ref_lost(Acc *a, const char *jid) {
    pthread_mutex_lock(&a->mu);
    for (int i = a->refs.n; i-- > 0;)
        if (!ref_lasts(a->refs.v[i].ref) && str_eq(a->refs.v[i].jid, jid)) { free(a->refs.v[i].ref); free(a->refs.v[i].jid); vec_del(&a->refs, i); }
    pthread_mutex_unlock(&a->mu);
}

// ── Posts ───────────────────────────────────────────────────────
static bool heirs(void (*run)(Acc *, Post *)) {
    return run == jmap_run_op_done || run == jmap_run_op_failed || run == jmap_run_made || run == jmap_run_sent || run == jmap_run_begun || run == jmap_run_draft_news || run == jmap_run_draft_files;
}
Post *jmap_post_new(const Acc *a, void (*run)(Acc *, Post *)) {
    Post *p = xcalloc(1, sizeof *p);
    p->gen = a ? a->gen : 0;
    p->run = run;
    p->heir = heirs(run);
    return p;
}
static void post_free(Post *p) {
    for (int i = 0; i < p->mails.n; i++) jmap_mail_free(&p->mails.v[i]);
    vec_free(&p->mails);
    buf_free(&p->buf);
    arena_free(&p->arena);
    free(p);
}
static void post_run(void *user) {
    Post *p = user;
    if (started || !p->gen) p->run(!p->gen ? NULL : p->heir ? acc_heir(p->gen) : acc_gen(p->gen), p);
    else if (p->images) p->run(NULL, p);
    post_free(p);
}
void jmap_post_send(Post *p) { loop_post(post_run, p); }

static void set_text(char **p, const char *s) { char *n = s ? xstrdup(s) : NULL; free(*p); *p = n; }
static void run_state(Acc *a, Post *p) {
    Account *m = a ? account_get(a->id) : NULL;
    if (!m) return;
    m->state = (AccState)p->kind;
    if (p->a && m->told) set_text(&a->refusal_said, m->error); // the trouble goes first, and what was refused comes back when it is over
    if (!p->a && !m->told && a->refusal_said) { set_text(&m->error, a->refusal_said); m->told = m->news = true; set_text(&a->refusal_said, NULL); }
    if (p->a || !m->told) set_text(&m->error, p->a), m->told = m->news = false; // that it is connected does not take back what was refused a moment ago
    model_changed(CH_ACCOUNTS);
}
void jmap_run_unsaid(Acc *a, Post *p) { // what was told is not so any more
    Account *m = a ? account_get(a->id) : NULL;
    if (a && str_eq(a->refusal_said, p->a)) set_text(&a->refusal_said, NULL);
    if (!m || !m->told || !str_eq(m->error, p->a)) return;
    set_text(&m->error, NULL), m->told = m->news = false;
    model_changed(CH_ACCOUNTS);
}
void jmap_post_state(Acc *a, AccState st, const char *why) {
    Post *p = jmap_post_new(a, run_state);
    p->kind = (int)st;
    if (why) p->a = arena_strndup(&p->arena, why, strlen(why));
    jmap_post_send(p);
}
void jmap_run_progress(Acc *a, Post *p) {
    Account *m = a ? account_get(a->id) : NULL;
    if (!m || m->sync == p->x) return;
    m->sync = p->x;
    model_changed(CH_ACCOUNTS);
}
void jmap_run_session(Acc *a, Post *p) {
    Account *m = a ? account_get(a->id) : NULL;
    if (!m) return;
    m->can_send_later = p->num;
    if (p->x > 0) m->max_files = (i64)p->uid, m->max_file = (i64)p->x; // not from the disk
    m->can_sieve = p->kind & 1 << CAP_SIEVE;
    m->can_vacation = p->kind & 1 << CAP_VACATION;
    m->can_calendar = p->kind & 1 << CAP_CALENDAR;
    m->can_contacts = p->kind & 1 << CAP_CONTACTS;
    m->can_busy = p->kind & 1 << CAP_AVAILABLE;
    m->can_share = p->kind & 1 << CAP_PRINCIPALS;
    model_changed(CH_ACCOUNTS);
}

// ── Ops that are still waiting, over what the server says ───────
static void overlay(char ***list, int *n, Arena *arena, const Strs *add, const Strs *del) {
    for (int i = 0; i < del->n; i++)
        for (int k = *n; k-- > 0;) if (str_ieq((*list)[k], del->v[i])) { (*list)[k] = (*list)[*n - 1]; --*n; }
    if (!add->n) return;
    char **v = arena_alloc(arena, (size_t)(*n + add->n) * sizeof *v);
    if (*n) memcpy(v, *list, (size_t)*n * sizeof *v);
    for (int i = 0; i < add->n; i++) {
        bool has = false;
        for (int k = 0; k < *n && !has; k++) has = str_ieq(v[k], add->v[i]);
        if (!has) v[(*n)++] = add->v[i];
    }
    *list = v;
}
static bool waiting_ops(const Acc *a, Arena *arena, Mail *m) { // false: it is being destroyed, or replaced
    for (int i = 0; i < a->shadows.n; i++) {
        const Shadow *s = &a->shadows.v[i];
        if ((s->type != OP_KEYWORDS && s->type != OP_BOXES && s->type != OP_DESTROY && s->type != OP_DRAFT && s->type != OP_WITHDRAW && s->type != OP_FILED) || !jmap_set_has(&s->ids, m->jid)) continue;
        if (s->type == OP_DESTROY && s->remove.n) { // what lies somewhere else too will only leave
            bool stays = false;
            for (int k = 0; k < m->n_boxes; k++) stays |= !jmap_strs_has(&s->remove, m->boxes[k]);
            if (!stays) return false;
            overlay(&m->boxes, &m->n_boxes, arena, &s->add, &s->remove);
            continue;
        }
        if (s->type == OP_DESTROY || s->type == OP_DRAFT || s->type == OP_WITHDRAW || s->type == OP_FILED) return false; // of a draft: the version before, and the newer one is shown
        if (s->type == OP_KEYWORDS) overlay(&m->kw, &m->n_kw, arena, &s->add, &s->remove);
        else overlay(&m->boxes, &m->n_boxes, arena, &s->add, &s->remove);
    }
    return true;
}
bool engine_waiting(Email *e) {
    Acc *a = acc_of(e->account);
    Arena arena = {0};
    if (!a) return true;
    Mail m = {.jid = e->jid, .kw = arena_alloc(&arena, sizeof(char *)), .n_kw = 1, .boxes = arena_alloc(&arena, (size_t)(e->boxes.n + 1) * sizeof(char *))};
    m.kw[0] = (char *)"$seen";
    for (int i = 0; i < e->boxes.n; i++) { const Mailbox *b = box_get(e->boxes.v[i]); if (b) m.boxes[m.n_boxes++] = b->jid; }
    char *is = jmap_ref_find(a, e->jid); // the server has it, and the program ended before the rest was done
    bool stays = waiting_ops(a, &arena, &m);
    if (is && stays) m.jid = is, stays = waiting_ops(a, &arena, &m);
    if (stays) {
        Vec(int) boxes = {0};
        for (int i = 0; i < m.n_boxes; i++) { int id = model_box_id(a->id, m.boxes[i]); if (id) vec_push(&boxes, id); }
        e->boxes.n = 0;
        for (int i = 0; i < boxes.n; i++) vec_push(&e->boxes, boxes.v[i]);
        vec_free(&boxes);
        e->snooze_until = 0;
        for (int i = 0; i < m.n_kw; i++) e->snooze_until = MAX(e->snooze_until, kw_snooze_time(m.kw[i]));
        model_keywords(e, (const char *const *)m.kw, m.n_kw);
    }
    free(is);
    arena_free(&arena);
    return stays;
}
static void move_str(char **to, char **from) { free(*to); *to = *from; *from = NULL; }
static void move_addrs(Addrs *to, Addrs *from) { addrs_free(to); *to = *from; *from = (Addrs){0}; }
void jmap_run_mails(Acc *a, Post *p) {
    if (!a) return;
    struct { const char *jid; int id; } memo[8] = {0}; // most letters lie in the same few mailboxes
    int slot = 0;
    for (int i = 0; i < p->mails.n; i++) {
        Mail *m = &p->mails.v[i];
        if (!waiting_ops(a, &p->arena, m)) continue;
        Email *e = m->full ? model_email(a->id, m->jid, m->thread) : model_find(a->id, m->jid);
        if (!e) continue;
        if (m->full) {
            Email *n = &m->e;
            char **to[] = {&e->subject, &e->preview, &e->message_id, &e->in_reply_to, &e->references, &e->list_unsub, &e->list_unsub_post, &e->list_id};
            char **from[] = {&n->subject, &n->preview, &n->message_id, &n->in_reply_to, &n->references, &n->list_unsub, &n->list_unsub_post, &n->list_id};
            for (int k = 0; k < COUNT(to); k++) move_str(to[k], from[k]);
            move_addrs(&e->from, &n->from); move_addrs(&e->to, &n->to); move_addrs(&e->cc, &n->cc);
            move_addrs(&e->bcc, &n->bcc); move_addrs(&e->reply_to, &n->reply_to);
            e->date = n->date; e->sent = n->sent; e->size = n->size;
            e->flags = (e->flags & ~(u32)(F_ATTACH | F_INVITE | F_SIGNED | F_ENCRYPTED | F_MDN_ASKED)) | n->flags;
        }
        e->boxes.n = 0;
        for (int k = 0; k < m->n_boxes; k++) {
            int id = 0;
            for (int c = 0; c < COUNT(memo) && !id; c++) if (memo[c].jid && !strcmp(memo[c].jid, m->boxes[k])) id = memo[c].id;
            if (!id && (id = model_box_id(a->id, m->boxes[k]))) { memo[slot].jid = m->boxes[k]; memo[slot].id = id; slot = (slot + 1) % COUNT(memo); }
            if (id) vec_push(&e->boxes, id);
        }
        e->snooze_until = 0;
        for (int k = 0; k < m->n_kw; k++) e->snooze_until = MAX(e->snooze_until, kw_snooze_time(m->kw[k]));
        e->send_at = m->send_at;
        model_keywords(e, (const char *const *)m->kw, m->n_kw);
        model_email_ready(e, m->is_new);
    }
    model_changed(CH_EMAILS);
}

// ── Objects from the server ─────────────────────────────────────
static bool belongs(int account, const char *email) {
    const Account *m = account_get(account);
    if (!m) return false;
    if (str_ieq(m->email, email)) return true;
    for (int i = 0; i < m->identities.n; i++) if (str_ieq(m->identities.v[i].email, email)) return true;
    const char *plus = email ? strchr(email, '+') : NULL, *at = email ? strrchr(email, '@') : NULL; // ana+shop@x.ge reaches ana@x.ge
    return plus && at && plus < at && !strncasecmp(m->email, email, (size_t)(plus - email)) && str_ieq(m->email + (plus - email), at);
}
static bool mine(const char *email, void *user) { // in a calendar somebody shares with us, we are still ourselves
    const Acc *a = user;
    return belongs(a->parent ? a->parent : a->id, email);
}
static const Json *waiting_object(Arena *arena, const Shadow *s) { // one that the server has yet to make, under the name we gave it
    if (s->type != OP_PUT || !s->json || jmap_set_at_any(&s->ids) || s->temp <= 0) return NULL;
    const Json *j = json_parse(arena, s->json, strlen(s->json));
    if (!j || j->type != J_OBJ) return NULL;
    Json *id = arena_alloc(arena, sizeof *id), *o = arena_alloc(arena, sizeof *o);
    char *ref = arena_printf(arena, "#%d", s->temp);
    *id = (Json){.type = J_STR, .key = "id", .str = ref, .len = (int)strlen(ref), .next = j->child};
    *o = (Json){.type = J_OBJ, .child = id, .len = j->len + 1};
    return o;
}
// The server's objects as they will be when everything that waits is done: so a
// change does not flicker away when old news arrives, and is there again after a
// restart without a network. One that is being deleted becomes a null.
static const char *kind_of(int type) { return type == T_BOX ? "Mailbox" : JMAP_TYPES[type].name; }
static bool concerns(const Shadow *s, const char *kind) {
    if (s->type == OP_BOX_SET || s->type == OP_BOX_DEL) return str_eq(kind, "Mailbox");
    if (s->type == OP_ANSWER) return str_eq(kind, "CalendarEvent");
    return (s->type == OP_PUT || s->type == OP_DEL) && str_eq(s->kind, kind);
}
static const Json *answered_event(Acc *a, Arena *arena, const Json *event, const Json *say) { // our own line among the guests
    const Json *people = json_get(event, "participants");
    for (const Json *p = people && people->type == J_OBJ ? people->child : NULL; p; p = p->next) {
        const char *at = json_str(p, "calendarAddress");
        if (!at) at = json_str(json_get(p, "sendTo"), "imip");
        if (!at) at = json_str(p, "email");
        if (str_istarts(at, "mailto:")) at += 7;
        if (!at || !mine(at, a)) continue;
        Json patch = {.type = J_OBJ}, x = {.type = J_OBJ};
        x = *jmap_json_patched(arena, p, say);
        x.key = arena_printf(arena, "participants/%s", p->key); // a key with a slash in it is left alone
        if (strchr(p->key, '/')) return event;
        patch.child = &x;
        patch.len = 1;
        return jmap_json_patched(arena, event, &patch);
    }
    return event;
}
static bool moving_away(const Acc *a, const char *kind, const char *id) { // it is being made in another account
    for (int i = 0; id && i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) {
            const Shadow *s = &accs.v[i]->shadows.v[k];
            if (s->from == a->id && str_eq(s->from_jid, id) && str_eq(s->kind, kind)) return true;
        }
    return false;
}
static bool anything_moves(void) {
    for (int i = 0; i < accs.n; i++) for (int k = 0; k < accs.v[i]->shadows.n; k++) if (accs.v[i]->shadows.v[k].from) return true;
    return false;
}
static const Json *under_ops(Acc *a, Arena *arena, int type, const Json *list) {
    const char *kind = kind_of(type);
    bool any = anything_moves();
    for (int i = 0; i < a->shadows.n; i++) any |= concerns(&a->shadows.v[i], kind);
    if (!any || !list || list->type != J_ARR) return list;
    Json *out = arena_alloc(arena, sizeof *out), **tail = &out->child;
    out->type = J_ARR;
    for (const Json *o = list->child; o; o = o->next) {
        const char *id = json_str(o, "id");
        const Json *now = moving_away(a, kind, id) ? NULL : o;
        for (int i = 0; i < a->shadows.n && now; i++) {
            const Shadow *s = &a->shadows.v[i];
            if (!concerns(s, kind) || !id || !jmap_set_has(&s->ids, id)) continue;
            if ((s->type == OP_DEL && !s->json) || s->type == OP_BOX_DEL) { now = NULL; break; }
            const Json *change = s->json ? json_parse(arena, s->json, strlen(s->json)) : NULL;
            if (!change || change->type != J_OBJ) continue;
            now = s->type == OP_ANSWER ? answered_event(a, arena, now, change) : jmap_json_patched(arena, now, change);
        }
        *tail = arena_alloc(arena, sizeof **tail);
        **tail = now ? *now : (Json){.type = J_NULL};
        (*tail)->next = NULL;
        tail = &(*tail)->next;
        out->len++;
    }
    // Identities come as a whole, so the new ones have to be among them
    for (int i = 0; i < a->shadows.n && type == T_IDENTITY; i++) {
        const Json *made = concerns(&a->shadows.v[i], kind) ? waiting_object(arena, &a->shadows.v[i]) : NULL;
        if (!made) continue;
        *tail = arena_alloc(arena, sizeof **tail);
        **tail = *made;
        (*tail)->next = NULL;
        tail = &(*tail)->next;
        out->len++;
    }
    return out;
}
static void take_boxes(Acc *a, const Json *list) {
    static const struct { const char *name; Role role; } NAMED[] = { // where the server knows no such role
        {"Archive", ROLE_ARCHIVE}, {"Snoozed", ROLE_SNOOZED}, {"Scheduled", ROLE_SCHEDULED}, {"Templates", ROLE_TEMPLATES}};
    for (const Json *j = list->child; j; j = j->next) if (json_str(j, "id")) model_box(a->id, json_str(j, "id"));
    for (const Json *j = list->child; j; j = j->next) {
        const char *id = json_str(j, "id"), *up = json_str(j, "parentId");
        if (!id) continue;
        Mailbox *b = model_box(a->id, id);
        jmap_box_from_json(j, b);
        if (a->parent) b->subscribed = true; // a server may leave it to us to subscribe to what others share; the person sees it anyway
        b->parent = up ? model_box_id(a->id, up) : 0;
        for (int i = 0; i < COUNT(NAMED) && !up && b->role == ROLE_NONE; i++)
            if (str_eq(b->name, NAMED[i].name)) {
                Mailbox *other = box_role(a->id, NAMED[i].role);
                if (!other || other == b || (other->jid && *other->jid == '#')) b->role = NAMED[i].role;
            }
    }
    model_changed(CH_BOXES);
}
static void take_identities(Acc *a, const Json *list) {
    Account *m = account_get(a->id);
    if (!m) return;
    for (int i = 0; i < m->identities.n; i++) {
        Identity *d = &m->identities.v[i];
        free(d->id); free(d->name); free(d->email); free(d->signature_html);
        addrs_free(&d->reply_to); addrs_free(&d->bcc);
    }
    m->identities.n = 0;
    for (const Json *j = list->child; j; j = j->next) {
        Identity d;
        if (!json_str(j, "id")) continue;
        jmap_identity_from_json(j, &d);
        vec_push(&m->identities, d);
    }
    model_changed(CH_ACCOUNTS);
}
static void take_quota(Acc *a, const Json *list) {
    Account *m = account_get(a->id);
    if (!m) return;
    m->quota_used = m->quota_total = 0;
    for (const Json *j = list->child; j; j = j->next) {
        i64 most = MAX(json_int(j, "hardLimit", 0), json_int(j, "limit", 0));
        if (!str_eq(json_str(j, "resourceType"), "octets") || most <= 0) continue;
        if (m->quota_total && !str_eq(json_str(j, "scope"), "account")) continue;
        m->quota_used = (u64)MAX(json_int(j, "used", 0), 0);
        m->quota_total = (u64)most;
    }
    model_changed(CH_ACCOUNTS);
}
static void event_drop(Acc *a, const char *jid, const char *const *keep, int n) { // its changed occurrences, but not those in keep
    size_t len = strlen(jid);
    for (int i = a->exceptions.n; i-- > 0;) {
        char *x = a->exceptions.v[i];
        if (strncmp(x, jid, len) || x[len] != '/') continue;
        bool stays = false;
        for (int k = 0; k < n && !stays; k++) stays = str_eq(x + len + 1, keep[k]);
        if (stays) continue;
        model_event_gone(a->id, x);
        free(x);
        vec_del(&a->exceptions, i);
    }
}
static void take_events(Acc *a, const Json *list, Arena *arena) {
    for (const Json *j = list->child; j; j = j->next) {
        const char *id = json_str(j, "id");
        const Json *in = json_get(j, "calendarIds");
        if (!id) continue;
        int calendar = in && in->child ? model_calendar(a->id, in->child->key)->id : 0;
        CalEvent *e = model_event(a->id, id);
        e->calendar = calendar;
        if (!jmap_event_from_json(j, e, mine, a)) { model_event_gone(a->id, id); event_drop(a, id, NULL, 0); continue; }
        Json **x;
        const char **when;
        int n = jmap_event_exceptions(arena, j, &x, &when);
        event_drop(a, id, when, n);
        for (int i = 0; i < n; i++) {
            char *xid = arena_printf(arena, "%s/%s", id, when[i]);
            CalEvent *o = model_event(a->id, xid);
            o->calendar = calendar;
            if (!jmap_event_from_json(x[i], o, mine, a)) { model_event_gone(a->id, xid); continue; }
            o->recurrence = jmap_event_occurrence(j, when[i]);
            bool known = false;
            for (int k = 0; k < a->exceptions.n && !known; k++) known = str_eq(a->exceptions.v[k], xid);
            if (!known) jmap_strs_add(&a->exceptions, xid);
        }
    }
    model_changed(CH_CALENDAR);
}
static Contact *contact_here(int account, const char *jid) { // model_contact would make it again, empty, when it is gone
    for (int i = 0; i < contact_count(); i++) if (contact_at(i)->account == account && str_eq(contact_at(i)->jid, jid)) return contact_at(i);
    return NULL;
}
// Which file is behind a picture that came with a contact. The model has it small, and gives it back when a change is undone, or to
// another contact or account: then the file itself goes, not what we made of it
typedef struct { u64 image; int account; char *src; } Origin;
static Vec(Origin) origins; // the newest ones
static void photo_set(Acc *a, Contact *c, const char *src, Image *im) { // takes im
    if (c->photo) image_free(c->photo);
    c->photo = im;
    if (im) jmap_map_put(&a->shown, c->jid, src); else jmap_set_del(&a->shown, c->jid);
    if (!im) return;
    if (origins.n == 20000) { for (int i = 0; i < 10000; i++) free(origins.v[i].src); origins.n -= 10000; memmove(origins.v, origins.v + 10000, (size_t)origins.n * sizeof *origins.v); }
    vec_push(&origins, ((Origin){im->id, a->id, xstrdup(src)}));
}
bool engine_photo(u64 image, Buf *out) {
    for (int i = origins.n; i-- > 0;) {
        if (origins.v[i].image != image) continue;
        const Acc *a = acc_of(origins.v[i].account);
        if (!a || !jmap_photo_kept(a, origins.v[i].src, out)) return false;
        if (out->n <= 4 << 20 && picture_type(out->p, out->n)) return true;
        buf_free(out);
        return false;
    }
    return false;
}
static void take_contacts(Acc *a, Post *p) {
    int at = 0;
    bool groups = false;
    for (const Json *j = p->json->child; j; j = j->next, at++) {
        const char *id = json_str(j, "id"), *uid = json_str(j, "uid");
        if (!id) continue;
        Contact *c = model_contact(a->id, id);
        ContactPhoto photo;
        jmap_contact_from_json(j, c, &photo);
        char src[JMAP_SRC];
        if (!jmap_photo_src(j, src)) { photo_set(a, c, NULL, NULL); jmap_set_del(&a->photos, id); }
        else {
            jmap_map_put(&a->photos, id, src);
            if (c->photo && str_eq(jmap_map_get(&a->shown, id), src)) {} // it has it already
            else if (p->images && p->images[at] && str_eq(p->ids[at], src)) { photo_set(a, c, src, p->images[at]); p->images[at] = NULL; }
            else if (photo.data) jmap_job_photo_here(a, id, src, photo.data); // chosen in an earlier run, and still on its way to the server
        }
        jmap_map_put(&a->uid_of, uid ? uid : id, id);
        groups |= json_get(j, "members") != NULL;
    }
    Set here = {0}; // id → the number the model has given it
    for (int i = 0; groups && i < contact_count(); i++) {
        char number[12];
        snprintf(number, sizeof number, "%d", contact_at(i)->id);
        if (contact_at(i)->account == a->id) jmap_map_put(&here, contact_at(i)->jid, number);
    }
    for (const Json *j = groups ? p->json->child : NULL; j; j = j->next) { // the members may have come after their group
        const Json *members = json_get(j, "members");
        if (!json_str(j, "id") || !members || members->type != J_OBJ) continue;
        Contact *c = model_contact(a->id, json_str(j, "id"));
        c->members.n = 0;
        for (const Json *x = members->child; x; x = x->next) {
            const char *number = jmap_map_get(&here, jmap_map_get(&a->uid_of, x->key));
            if (number) vec_push(&c->members, atoi(number)); // a group may go on listing one that was deleted
        }
    }
    jmap_set_free(&here);
    model_changed(CH_CONTACTS);
}
void jmap_run_objects(Acc *a, Post *p) {
    if (a && p->json) p->json = under_ops(a, &p->arena, p->kind, p->json);
    if (a && p->json) switch (p->kind) {
    case T_BOX: take_boxes(a, p->json); break;
    case T_IDENTITY: take_identities(a, p->json); break;
    case T_QUOTA: take_quota(a, p->json); break;
    case T_CALENDAR:
        for (const Json *j = p->json->child; j; j = j->next)
            if (json_str(j, "id")) jmap_calendar_from_json(j, model_calendar(a->id, json_str(j, "id")));
        model_changed(CH_CALENDAR);
        break;
    case T_EVENT: take_events(a, p->json, &p->arena); break;
    case T_CONTACT: take_contacts(a, p); break;
    default: break;
    }
    for (int i = 0; p->images && i < p->n; i++) image_free(p->images[i]);
}
// A draft that was saved in an earlier run and has not reached the server: a letter among the drafts, as if it had
static void show_draft(Acc *a, Shadow *s) {
    char ref[16], key[80];
    const Mailbox *in = box_role(a->id, ROLE_DRAFTS);
    const Account *m = account_get(a->id);
    Rec *r = in && m ? jmap_rec_read(s->json, strlen(s->json)) : NULL;
    if (!r) return;
    s->late = false;
    r->key = s->key;
    snprintf(ref, sizeof ref, "#%d", s->temp);
    bool newer = false;
    for (int i = 0; i < a->shadows.n; i++) newer |= (a->shadows.v[i].type == OP_DRAFT || a->shadows.v[i].type == OP_SEND || a->shadows.v[i].type == OP_FILED || (a->shadows.v[i].type == OP_WITHDRAW && a->shadows.v[i].key > s->key)) && jmap_set_has(&a->shadows.v[i].ids, ref);
    for (int i = 0; i < r->replaces.n; i++) model_email_gone(a->id, r->replaces.v[i]);
    Draft *d = r->op->draft;
    for (int i = 0; d && d->mark && i < a->shadows.n; i++) newer |= a->shadows.v[i].type == OP_WITHDRAW && a->shadows.v[i].key > s->key && str_eq(a->shadows.v[i].mark, d->mark);
    if (newer || !d) { jmap_rec_free(r); return; }
    if (r->bad) model_draft_news(a->id, s->temp, DRAFT_REFUSED, r->bad);
    Email *e = model_email(a->id, ref, NULL);
    const Identity *who = NULL;
    for (int i = 0; i < m->identities.n; i++) if (str_eq(m->identities.v[i].id, d->identity)) who = &m->identities.v[i];
    const char *name = who ? who->name : m->name;
    addrs_free(&e->from);
    vec_push(&e->from, ((Addr){name ? xstrdup(name) : NULL, xstrdup(who ? who->email : m->email)}));
    move_addrs(&e->to, &d->to); move_addrs(&e->cc, &d->cc); move_addrs(&e->bcc, &d->bcc); move_addrs(&e->reply_to, &d->reply_to);
    move_str(&e->subject, &d->subject);
    move_str(&e->message_id, &r->message_id); move_str(&e->in_reply_to, &r->in_reply_to); move_str(&e->references, &r->references);
    Buf t = {0};
    if (d->plain || !d->html) buf_str(&t, d->text ? d->text : ""); else jmap_signature_text(d->html, &t);
    for (char *c = t.p; c && *c; c++) if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
    int n = (int)MIN(t.n, (size_t)200);
    if ((size_t)n < t.n) n = utf8_prev(t.p, n);
    free(e->preview);
    e->preview = xstrndup(t.p ? t.p : "", (size_t)n);
    e->size = t.n;
    buf_free(&t);
    free(e->html); free(e->text);
    e->html = e->text = NULL;
    if (d->plain) move_str(&e->text, &d->text); else move_str(&e->html, &d->html);
    e->body = BODY_READY;
    e->date = e->sent = r->made;
    e->flags = F_DRAFT | F_SEEN;
    for (int i = 0; i < e->files.n; i++) { Attachment *f = &e->files.v[i]; free(f->part); free(f->blob); free(f->name); free(f->type); free(f->cid); }
    e->files.n = 0;
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        Buf part = {0}, blob = {0};
        jmap_kept_name(a, r, i, key);
        buf_fmt(&part, "%d", i + 2);
        buf_str(&blob, f->blob ? f->blob : KEPT_BLOB);
        if (!f->blob) buf_str(&blob, key);
        vec_push(&e->files, ((Attachment){.part = part.p, .blob = blob.p, .name = f->name, .type = f->type, .cid = f->cid, .size = f->size, .inline_ = f->cid != NULL}));
        if (!f->cid) e->flags |= F_ATTACH;
        f->name = f->type = f->cid = NULL;
        e->size += f->size;
    }
    e->boxes.n = 0;
    vec_push(&e->boxes, in->id);
    model_email_ready(e, false);
    model_changed(CH_EMAILS | CH_BODY);
    jmap_rec_free(r);
}
static void show_waiting(Acc *a) { // what an earlier run made here, and the server does not know yet
    for (int i = 0; i < a->shadows.n; i++) if (a->shadows.v[i].late && a->shadows.v[i].type == OP_DRAFT) show_draft(a, &a->shadows.v[i]);
    static const int ORDER[] = {T_CALENDAR, T_EVENT, T_CONTACT}; // an event may lie in a new calendar
    for (int k = 0; k < COUNT(ORDER); k++)
        for (int i = 0; i < a->shadows.n; i++) {
            Shadow *s = &a->shadows.v[i];
            if (!s->late || !concerns(s, kind_of(ORDER[k]))) continue;
            Post p = {.kind = ORDER[k]};
            const Json *o = waiting_object(&p.arena, s);
            if (o) {
                Json list = {.type = J_ARR, .child = (Json *)o, .len = 1};
                p.json = &list;
                s->late = false;
                jmap_run_objects(a, &p);
            }
            arena_free(&p.arena);
        }
}
void jmap_run_loaded(Acc *a, Post *p) {
    (void)p;
    if (!a) return;
    a->loaded = true;
    show_waiting(a);
    Account *m = account_get(a->id);
    if (m) m->loaded = true;
    model_changed(CH_ACCOUNTS);
}
void jmap_run_photo(Acc *a, Post *p) {
    Contact *c = a && p->images[0] ? contact_here(a->id, p->a) : NULL;
    if (c && str_eq(jmap_map_get(&a->photos, p->a), p->b) && !(c->photo && str_eq(jmap_map_get(&a->shown, p->a), p->b))) { // else it has another one by now, or this one
        photo_set(a, c, p->b, p->images[0]);
        p->images[0] = NULL;
        model_changed(CH_CONTACTS);
    }
    image_free(p->images[0]);
}
void jmap_run_gone(Acc *a, Post *p) {
    for (int i = 0; a && i < p->n; i++) {
        const char *id = p->ids[i];
        switch (p->kind) {
        case T_BOX: model_box_gone(a->id, id); break;
        case T_EMAIL: model_email_gone(a->id, id); break;
        case T_EVENT: event_drop(a, id, NULL, 0); model_event_gone(a->id, id); break;
        case T_CONTACT: model_contact_gone(a->id, id); jmap_set_del(&a->photos, id); jmap_set_del(&a->shown, id); break;
        case T_CALENDAR: model_calendar_gone(a->id, id); break;
        default: break;
        }
    }
    if (a) model_changed(p->kind == T_BOX ? CH_BOXES : p->kind == T_EMAIL ? CH_EMAILS : p->kind == T_CONTACT ? CH_CONTACTS : CH_CALENDAR);
}

// ── What became of an op ────────────────────────────────────────
static void shadow_free(Shadow *s) {
    jmap_set_free(&s->ids);
    jmap_strs_free(&s->add); jmap_strs_free(&s->remove);
    free(s->kind);
    free(s->json);
    free(s->mark); free(s->name);
    free(s->from_jid);
}
void jmap_run_op_done(Acc *a, Post *p) {
    for (int i = 0; a && i < a->shadows.n; i++)
        if (a->shadows.v[i].uid == p->uid) { shadow_free(&a->shadows.v[i]); vec_del(&a->shadows, i); break; }
    if (a) model_changed(CH_OUTBOX);
}
void jmap_run_op_failed(Acc *a, Post *p) {
    jmap_run_op_done(a, p);
    if (!a) return;
    Rec *r = NULL;
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->refused.n && !r; i++) if (a->refused.v[i]->uid == p->uid) { r = a->refused.v[i]; vec_del(&a->refused, i); }
    pthread_mutex_unlock(&a->mu);
    if (!r) return; // told already
    const Op *o = r->op;
    // Opening a letter marks it as read, and nobody has asked for that: where it may not be, it is taken back quietly (442)
    bool seen = a->parent && o->type == OP_KEYWORDS && o->quiet;
    if (!seen) model_op_failed(o, p->a);
    Acc *old = o->from ? acc_of(o->from) : NULL;
    if (old) {
        Buf b = {0};
        buf_fmt(&b, "%c%s", str_eq(o->kind, "ContactCard") ? 'K' : 'V', o->from_jid);
        pthread_mutex_lock(&old->mu); // there it still is: shown again
        vec_push(&old->again, b.p);
        pthread_cond_signal(&old->wake);
        pthread_mutex_unlock(&old->mu);
    }
    jmap_rec_forget(a, r);
    jmap_rec_free(r);
}
void jmap_sent_key(int account, int temp, char out[60]) { snprintf(out, 60, "op-sent/%d/%d", account, temp); }
void jmap_doubt_key(int account, int temp, char out[60]) { snprintf(out, 60, "op-doubt/%d/%d", account, temp); }
void jmap_finished_name(int account, int temp, char out[80]) { snprintf(out, 80, "doubt/%d/%d", account, temp); }
static bool same_name(const char *a, const char *b) { // with < > or without
    a += *a == '<', b += *b == '<';
    const size_t n = strcspn(a, ">");
    return n && n == strcspn(b, ">") && !strncmp(a, b, n);
}
bool engine_goes_by(int account, int temp, const char *message_id) {
    Acc *a = acc_of(account);
    if (!a || !temp || !message_id || !*message_id) return false;
    for (int i = 0; i < a->shadows.n; i++) if (a->shadows.v[i].name && a->shadows.v[i].temp == temp && same_name(a->shadows.v[i].name, message_id)) return true;
    char key[60];
    Buf was = {0};
    jmap_doubt_key(account, temp, key);
    const bool is = jmap_db_get(local, key, &was) && was.n && same_name(was.p, message_id);
    buf_free(&was);
    return is;
}
void engine_finished_gone(int account, int temp) {
    char key[80];
    jmap_finished_name(account, temp, key);
    jmap_kept_del(key);
    jmap_doubt_key(account, temp, key);
    if (local) jmap_db_del(local, key);
}
void engine_back_gone(const char *letter, int rev, int files) {
    char key[80];
    for (int i = 0; i < files; i++) kept_back_name(letter, rev, i, key), jmap_finished_drop(key), jmap_kept_del(key);
}
typedef struct { char letter[17]; int sent, files; bool back; } Back;
typedef Vec(Back) Backs;
static void find_back(const char *key, const char *v, size_t n, void *user) { // draft.c writes them: posted_text
    Backs *all = user;
    char s[80];
    long long since;
    int rev, more;
    Back b = {0};
    snprintf(s, sizeof s, "%.*s", (int)MIN(n, sizeof s - 1), v);
    snprintf(b.letter, sizeof b.letter, "%s", strrchr(key, '/') + 1);
    if (sscanf(s, "%lld %d %d %d %d", &since, &rev, &more, &b.sent, &b.files) == 5 && b.files > 0 && b.files < 10000) b.back = rev < 0, vec_push(all, b);
}
static void find_doubt(const char *key, const char *v, size_t n, void *user) { (void)v; (void)n; jmap_strs_add(user, key); }
static char heard[60]; // the news that model_sent is just telling: it goes in one record with the outbox that has taken it in (engine_save_blob)
static void tell_sent(const char *key, int temp, Sent how, const char *why) { // by the interface
    snprintf(heard, sizeof heard, "%s", key);
    model_sent(temp, how, why);
    if (*heard) jmap_db_del(local, heard); // nothing in the outbox has changed
    *heard = 0;
}
void jmap_run_sent(Acc *a, Post *p) {
    if (!a) return;
    char key[60];
    jmap_sent_key(a->id, p->num, key);
    if (!jmap_db_has(local, key)) { jmap_unwire_told(a, p->num); return; } // told already, when the files were opened
    if (p->flag) model_partly(p->num, p->b);
    tell_sent(key, p->num, (Sent)p->kind, p->a);
    jmap_unwire_told(a, p->num); // from here on the outbox knows. Before, it had to hear that it is too late (544)
    jmap_db_commit(local, false);
}
void jmap_run_begun(Acc *a, Post *p) { if (a) model_begun(p->num); }
void jmap_run_draft_files(Acc *a, Post *p) { if (a && p->n) model_draft_files(a->id, p->num, (const char *const *)p->ids, p->n); }
void jmap_run_draft_news(Acc *a, Post *p) { if (a) model_draft_news(a->id, p->num, (DraftNews)(int)p->x, p->a); }
void jmap_run_made(Acc *a, Post *p) {
    if (!a) return;
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", p->num);
    for (int i = 0; str_eq(p->a, "Email") && i < a->shadows.n; i++) // the server speaks of it by this name from now on
        if (jmap_set_has(&a->shadows.v[i].ids, ref)) jmap_set_add(&a->shadows.v[i].ids, p->b);
    if (*p->a) model_put_made(p->a, p->num, p->b);
    else model_box_made(p->num, p->b);
}
void jmap_run_search(Acc *a, Post *p) { if (a) model_search_result(p->num, a->id, (const char *const *)p->ids, p->n, p->flag); }
void jmap_run_local(Acc *a, Post *p) {
    if (!a) return;
    engine_save_blob(p->a, p->b);
    model_changed(CH_SETTINGS);
}
void jmap_run_body(Acc *a, Post *p) {
    Email *e = a ? model_find(a->id, p->ids[0]) : NULL;
    if (!e) return;
    if (p->json) jmap_body_from_json(p->json, e), jmap_begins_add(a->id, p->buf.p, p->buf.n);
    model_body(e, p->json ? BODY_READY : BODY_FAILED);
    model_changed(CH_BODY);
}
void jmap_run_blob(Acc *a, Post *p) {
    (void)a;
    p->fn.blob(p->a ? NULL : p->buf.p ? p->buf.p : "", p->a ? 0 : p->buf.n, p->a, p->user);
}

// ── Whom to trust ───────────────────────────────────────────────
// Hosts that may be given the password of an address: said yes to, or signed in to while setting up
typedef struct { char *email, *host; } Accepted;
static Vec(Accepted) accepted;
void jmap_accept(const char *email, const char *host) {
    if (!email || !host || !*host) return;
    for (int i = 0; i < accepted.n; i++) if (str_ieq(accepted.v[i].email, email) && str_ieq(accepted.v[i].host, host)) return;
    vec_push(&accepted, ((Accepted){xstrdup(email), xstrdup(host)}));
}
static void accepted_for(const char *email, Strs *out) {
    for (int i = 0; i < accepted.n; i++) if (str_ieq(accepted.v[i].email, email)) jmap_strs_add(out, accepted.v[i].host);
}
void account_accept_host(const char *email, const char *host) { jmap_accept(email, host); }
// Tokens from a sign-in, until the account is added
typedef struct { char *email; Grant g; } Granted;
static Vec(Granted) granted;
static void granted_drop(int i) { free(granted.v[i].email); jmap_grant_free(&granted.v[i].g); vec_del(&granted, i); }
static int granted_for(const char *email) {
    for (int i = 0; i < granted.n; i++) if (str_ieq(granted.v[i].email, email)) return i;
    return -1;
}
void jmap_granted(const char *email, Grant *g) {
    int old = granted_for(email);
    if (old >= 0) granted_drop(old);
    vec_push(&granted, ((Granted){xstrdup(email), *g}));
    *g = (Grant){0};
}
static void sign_in(const char *email, const char *server, int way, SetupState *st) {
    if (engine_is_demo()) { *st = (SetupState){.done = true, .ways = WAY_PASSWORD}; snprintf(st->text, sizeof st->text, "%s", tr("This is the demo mailbox, which never goes online.")); return; }
    Strs hosts = {0};
    accepted_for(email, &hosts);
    jmap_flow_start(email, server, way, &hosts, st);
    jmap_strs_free(&hosts);
}
void account_ways(const char *email, const char *server, SetupState *st) { sign_in(email, server, 0, st); }
void account_sign_in(const char *email, const char *server, int way, SetupState *st) { sign_in(email, server, way == WAY_CODE ? WAY_CODE : WAY_BROWSER, st); }
void account_sign_in_stop(SetupState *st) { jmap_flow_stop(st); }

// ── Doing things ────────────────────────────────────────────────
static const char *plain_id(const char *s) { return s && *s == '<' ? s + 1 : s; } // ids go to the server without < >
// What the draft's ids mean now. An id of another account is a stranger here: the same few characters name another letter
static const Email *of_account(const Email *e, int account) { return e && e->account == account ? e : NULL; }
void jmap_own_name(Rec *r) {
    if (r->op->type == OP_DRAFT || !r->op->json) return;
    Piece p;
    if (!part_at(r->op->json, 0, &p)) return;
    const char *end = memmem(p.msg, p.n, "\r\n\r\n", 4), *own = memmem(p.msg, p.n, "\r\nMessage-ID: <", 15);
    size_t n = own ? strcspn(own + 15, ">\r\n") : 0;
    if (!n || !end || own > end) return;
    free(r->message_id);
    r->message_id = xstrndup(own + 15, n);
}
static void note_mail(Rec *r, const Draft *d) {
    const Email *re = d->reply_to_email ? email_get(d->reply_to_email) : NULL, *fw = d->forward_email ? email_get(d->forward_email) : NULL;
    const Email *was = d->draft_email ? email_get(d->draft_email) : NULL;
    u8 rnd[16];
    Buf b = {0};
    random_bytes(rnd, sizeof rnd);
    for (int i = 0; i < 16; i++) buf_fmt(&b, "%02x", rnd[i]);
    const Account *m = account_get(r->op->account);
    const char *at = m ? strrchr(m->email ? m->email : "", '@') : NULL;
    if (r->op->type == OP_DRAFT && d->mark) { // found again by it; the letter that is sent has a name of its own
        b.n = 0;
        mark_version(&b, d->mark, r->key);
    }
    buf_fmt(&b, "%s", at && at[1] ? at : "@localhost");
    r->message_id = b.p;
    jmap_own_name(r); // when an answer is lost
    if (re && re->message_id) {
        const char *id = plain_id(re->message_id);
        int n = (int)strcspn(id, ">");
        Buf refs = {0}, to = {0};
        buf_fmt(&to, "<%.*s>", n, id);
        buf_fmt(&refs, "%s%s%s", re->references ? re->references : re->in_reply_to ? re->in_reply_to : "", re->references || re->in_reply_to ? " " : "", to.p);
        r->in_reply_to = to.p;
        r->references = refs.p;
    } else if (was) { // a letter begun earlier: it still answers the same one
        if (was->in_reply_to) r->in_reply_to = xstrdup(was->in_reply_to);
        if (was->references) r->references = xstrdup(was->references);
    }
    re = of_account(re, r->op->account); fw = of_account(fw, r->op->account); was = of_account(was, r->op->account);
    if (re && *re->jid != '#') r->answers = xstrdup(re->jid);
    if (fw && *fw->jid != '#') r->forwards = xstrdup(fw->jid);
    if (was && !strchr(was->jid, ':') && (*was->jid != '#' || atoi(was->jid + 1) != d->id)) jmap_strs_add(&r->replaces, was->jid); // "#17": saved by an earlier run, and not on the server yet
    for (int i = 0; i < r->op->draft->files.n; i++) { // nor a file: it goes up again from here, or the letter says that it is missing
        OutFile *f = &r->op->draft->files.v[i];
        if (!f->blob || *f->blob == '#' || !f->blob_in || f->blob_in == r->op->account) continue;
        free(f->blob);
        f->blob = NULL;
    }
    r->draft_id = d->id;
    r->send_at = d->send_at;
}
static void shadow_add(Acc *a, const Rec *r) {
    const Op *o = r->op;
    Shadow s = {.uid = r->uid, .key = r->key, .type = o->type, .kind = o->kind ? xstrdup(o->kind) : NULL};
    s.counts = o->type != OP_SEND || r->send_at <= time(NULL) + 120;
    s.late = r->late;
    s.temp = o->temp;
    if (o->from) s.from = o->from, s.from_jid = xstrdup(o->from_jid);
    if (r->late && (o->type == OP_DRAFT || o->type == OP_SEND || o->type == OP_FILED)) for (int i = 0; i < r->replaces.n; i++) jmap_set_add(&s.ids, r->replaces.v[i]);
    if (r->late && o->type == OP_WITHDRAW) { char ref[16]; snprintf(ref, sizeof ref, "#%d", -r->draft_id); jmap_set_add(&s.ids, ref); }
    if (o->type == OP_WITHDRAW && o->name) s.mark = xstrdup(o->name);
    if (o->type == OP_SEND && r->message_id) s.name = xstrdup(r->message_id);
    s.looked = r->late && ((o->type == OP_WITHDRAW && r->pauses > (o->n_add > 0)) || (o->type == OP_UNSEND && r->pauses)); // a second look, which nobody waits for
    s.counts &= !s.looked;
    if (r->late && o->type == OP_DRAFT) { Buf b = {0}; jmap_rec_write(r, &b); s.json = b.p; } // to show it
    if (o->json && (o->type == OP_BOX_SET || o->type == OP_PUT || o->type == OP_ANSWER)) s.json = xstrdup(o->json);
    for (int i = 0; i < o->n; i++) {
        const char *slash = str_eq(o->kind, "CalendarEvent") || o->type == OP_ANSWER ? strchr(o->jids[i], '/') : NULL;
        if (!slash) { jmap_set_add(&s.ids, o->jids[i]); continue; }
        // One occurrence of a series: what is changed is the series
        char *master = xstrndup(o->jids[i], (size_t)(slash - o->jids[i]));
        jmap_set_add(&s.ids, master);
        free(master);
        if (o->type != OP_DEL) continue;
        Buf b = {0};
        buf_fmt(&b, "{\"recurrenceOverrides/%s\":null}", slash + 1);
        free(s.json);
        s.json = b.p;
    }
    for (int i = 0; i < o->n_add; i++) jmap_strs_add(&s.add, o->add[i]);
    for (int i = 0; i < o->n_remove; i++) jmap_strs_add(&s.remove, o->remove[i]);
    vec_push(&a->shadows, s);
    if (!r->late && o->type == OP_PUT && str_eq(o->kind, "ContactCard") && strstr(o->json ? o->json : "", "\"data:")) { // the model has this picture already
        Arena arena = {0};
        char src[JMAP_SRC], ref[16];
        const Json *j = json_parse(&arena, o->json, strlen(o->json));
        snprintf(ref, sizeof ref, "#%d", o->temp);
        if (j && jmap_photo_src(jmap_json_patched(&arena, NULL, j), src)) jmap_map_put(&a->shown, o->n ? o->jids[0] : ref, src), jmap_map_put(&a->photos, o->n ? o->jids[0] : ref, src);
        arena_free(&arena);
    }
}
static pthread_mutex_t key_one = PTHREAD_MUTEX_INITIALIZER;
static u64 key_last;
void jmap_key_floor(u64 k) {
    pthread_mutex_lock(&key_one);
    key_last = MAX(key_last, k);
    pthread_mutex_unlock(&key_one);
}
u64 jmap_key_now(void) {
    pthread_mutex_lock(&key_one);
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    u64 k = (u64)t.tv_sec * 1000000 + (u64)t.tv_nsec / 1000;
    k = key_last = MAX(k, key_last + 1);
    pthread_mutex_unlock(&key_one);
    return k;
}
// Every op that the interface makes gets its mark here: that of the account in whose queue it is put, and of the one from which something comes
static void mark_ours(const Acc *a, Rec *r) {
    const Acc *from = r->op->from ? acc_of(r->op->from) : NULL;
    snprintf(r->whose, sizeof r->whose, "%s", *a->whose_seen ? a->whose_seen : "-");
    if (r->op->from) snprintf(r->from_whose, sizeof r->from_whose, "%s", from && *from->whose_seen ? from->whose_seen : "-");
}
void engine_push(Op *o) { engine_push_with(o, NULL, NULL); }
void engine_push_with(Op *o, const char *blob, const char *json) {
    if (!o) return;
    Acc *a = acc_of(o->account);
    if (!a) { model_op_failed(o, tr("This account is no longer here.")); op_free(o); return; }
    if (o->foreign || o->whose != o->n + (o->type == OP_BOXES || o->type == OP_DESTROY ? o->n_add + o->n_remove : 0)) { // see op_id: a mistake of ours, and not one to carry out
        log_msg("engine: refused an op of type %d with ids of another account", (int)o->type);
        model_op_failed(o, tr("This was not done: it would have changed something in another account."));
        op_free(o);
        return;
    }
    Rec *r = xcalloc(1, sizeof *r);
    r->op = o;
    r->uid = ++last_uid;
    r->made = time(NULL);
    r->key = jmap_key_now();
    mark_ours(a, r);
    r->own = true;
    if (o->draft) note_mail(r, o->draft);
    if (o->type == OP_WITHDRAW) r->draft_id = o->draft_id;
    shadow_add(a, r);
    if (o->type == OP_FILED) { // under the name it went by: what answers it says that one
        char key[60];
        Buf was = {0};
        jmap_doubt_key(a->id, o->temp, key);
        if (jmap_db_get(local, key, &was) && was.n) free(r->message_id), r->message_id = xstrndup(was.p, was.n);
        buf_free(&was);
    }
    bool files = (o->type == OP_SEND || o->type == OP_FILED) && o->json;
    for (int i = 0; o->draft && i < o->draft->files.n; i++) files |= !o->draft->files.v[i].blob || *o->draft->files.v[i].blob == '#';
    jmap_rec_due(r, files); // the worker copies them
    char now[24];
    snprintf(now, sizeof now, "%llu", (unsigned long long)r->key);
    jmap_db_together(local, true); // no other lock is taken before its end
    if (blob) jmap_db_put(local, blob, json, strlen(json));
    jmap_db_put(local, "op-last", now, strlen(now));
    jmap_rec_save(a, r); // at once: whatever happens now, it is not lost
    jmap_db_together(local, false);
    if (o->type == OP_SEND || o->type == OP_FILED) jmap_finished_keep(a, r);
    pthread_mutex_lock(&a->mu);
    vec_push(&a->incoming, r);
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}
bool mail_kept(void) { // the writing is for the workers: a disk may hang
    if (engine_is_demo() || (jmap_db_kept(local) && !atomic_load(&jmap_files_due))) return true;
    for (int i = 0; i < accs.n; i++) {
        if (pthread_mutex_trylock(&accs.v[i]->mu)) continue;
        accs.v[i]->unkept = true;
        pthread_cond_signal(&accs.v[i]->wake);
        pthread_mutex_unlock(&accs.v[i]->mu);
    }
    return false;
}
// ── From one account to another ─────────────────────────────────
static void hand_on(Acc *a) { // the new account has made it: the old one is told to delete it
    Vec(Moved) all = {0};
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->moved.n; i++) vec_push(&all, a->moved.v[i]);
    a->moved.n = 0;
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < all.n; i++) {
        Acc *old = acc_of(all.v[i].to);
        Rec *r = old ? jmap_rec_read(all.v[i].json, strlen(all.v[i].json)) : NULL;
        if (r) {
            r->op->account = old->id;
            r->uid = ++last_uid;
            r->key = all.v[i].key;
            shadow_add(old, r);
            pthread_mutex_lock(&old->mu);
            vec_push(&old->incoming, r);
            pthread_cond_signal(&old->wake);
            pthread_mutex_unlock(&old->mu);
        }
        free(all.v[i].json);
    }
    vec_free(&all);
}
// The files of what moves: only the old account can read them, so its own threads fetch them
typedef struct { u64 gen, uid; int from; char *blob; } Fetch;
static Vec(Fetch *) fetches;
static void fetch_free(Fetch *f) {
    for (int i = 0; i < fetches.n; i++) if (fetches.v[i] == f) { vec_del(&fetches, i); break; }
    free(f->blob);
    free(f);
}
static void fetched(const void *data, size_t n, const char *err, void *user) {
    Fetch *f = user;
    Acc *a = acc_heir(f->gen);
    const Account *old = account_get(f->from);
    if (a && (!err || !old || old->state == ACC_OK)) { // without a connection there it is asked again later
        Arrived x = {.uid = f->uid, .blob = xstrdup(f->blob), .err = err ? xstrdup(err) : NULL};
        if (!err) buf_add(&x.data, data, n);
        pthread_mutex_lock(&a->mu);
        vec_push(&a->arrived, x);
        pthread_cond_signal(&a->wake);
        pthread_mutex_unlock(&a->mu);
    }
    fetch_free(f);
}
void jmap_run_fetch(Acc *a, Post *p) {
    Acc *old = a ? acc_of(p->num) : NULL;
    for (int i = 0; a && i + 2 < p->n; i += 3) {
        Fetch *f = xcalloc(1, sizeof *f);
        *f = (Fetch){a->gen, p->uid, p->num, xstrdup(p->ids[i])};
        vec_push(&fetches, f);
        if (old) jmap_job_blob(old, p->ids[i], p->ids[i + 1], p->ids[i + 2], fetched, f);
        else fetched(NULL, 0, tr("This account is no longer here."), f);
    }
}
void jmap_run_moved(Acc *a, Post *p) { (void)p; if (a) hand_on(a); }
char *engine_object(int account, const char *kind, const char *jid) {
    Acc *a = engine_is_demo() ? NULL : acc_of(account);
    int t = str_eq(kind, "ContactCard") ? T_CONTACT : T_EVENT;
    char key[600];
    Buf b = {0};
    if (!a || !jid || *jid == '#') return NULL;
    snprintf(key, sizeof key, "%c%.590s", JMAP_TYPES[t].prefix, jid);
    pthread_mutex_lock(&a->mu); // the worker may just be changing to another file
    bool there = a->store && jmap_db_get(a->store, key, &b);
    pthread_mutex_unlock(&a->mu);
    if (!there) { buf_free(&b); return NULL; }
    Arena arena = {0}; // with what was done here and is still on its way
    Json *o = json_parse(&arena, b.p, b.n), list = {.type = J_ARR, .child = o, .len = 1};
    const Json *now = o ? under_ops(a, &arena, t, &list)->child : NULL;
    buf_free(&b);
    if (now && now->type == J_OBJ) json_write(now, &b);
    arena_free(&arena);
    return b.p;
}
char *engine_move_back(int account, const char *kind, const char *jid, int to) {
    Acc *a = engine_is_demo() ? NULL : acc_of(account);
    int at = -1;
    for (int i = 0; a && jid && *jid == '#' && i < a->shadows.n; i++) if (a->shadows.v[i].temp == atoi(jid + 1) && a->shadows.v[i].type == OP_PUT && a->shadows.v[i].from == to && str_eq(a->shadows.v[i].kind, kind)) at = i;
    if (at < 0) return NULL;
    Op *o = op_new(OP_DEL, account);
    o->kind = xstrdup(kind);
    o->back = o->quiet = true;
    op_id(o, &o->jids, &o->n, account, jid);
    Rec *r = xcalloc(1, sizeof *r);
    r->op = o; r->uid = ++last_uid; r->made = time(NULL); r->key = jmap_key_now(); r->own = true;
    mark_ours(a, r);
    jmap_rec_save(a, r);
    shadow_add(a, r); // before the worker has it
    pthread_mutex_lock(&a->mu);
    bool late = false; // made this very moment: then it is a move like any other, the other way
    for (int i = 0; i < a->moved.n; i++) late |= a->moved.v[i].temp == a->shadows.v[at].temp;
    if (!late) { vec_push(&a->incoming, r); pthread_cond_signal(&a->wake); }
    pthread_mutex_unlock(&a->mu);
    if (late) {
        shadow_free(&a->shadows.v[a->shadows.n - 1]);
        a->shadows.n--;
        jmap_rec_forget(a, r);
        jmap_rec_free(r);
        hand_on(a); // before what comes now
        return NULL;
    }
    Shadow *s = &a->shadows.v[at];
    char *was = s->from_jid;
    s->from = 0;
    s->from_jid = NULL;
    return was;
}
static int wired_at(const Acc *a, int temp) { for (int i = 0; i < a->wired.n; i++) if (a->wired.v[i].temp == temp) return i; return -1; }
static TakenBack too_late(const Acc *a, int temp) { // under mu
    enum { SURE = 30 }; // seconds: as long as it may take to call it off
    int i = wired_at(a, temp);
    if (i < 0) return TAKEN;
    return !a->wired.v[i].at || a->wired.v[i].at < time(NULL) + SURE ? TAKEN_TOO_LATE : a->ses ? TAKEN : TAKEN_NO_LINE;
}
bool jmap_taken(Acc *a, int temp) {
    pthread_mutex_lock(&a->mu);
    bool yes = false;
    for (int i = 0; i < a->taken.n; i++) yes |= a->taken.v[i] == temp;
    pthread_mutex_unlock(&a->mu);
    return yes;
}
bool jmap_wire(Acc *a, int temp, i64 at) {
    pthread_mutex_lock(&a->mu);
    bool free_ = true;
    for (int i = 0; i < a->taken.n; i++) free_ &= a->taken.v[i] != temp;
    int i = wired_at(a, temp);
    if (free_ && i >= 0) a->wired.v[i].at = at;
    else if (free_) vec_push(&a->wired, ((Wired){temp, at}));
    pthread_mutex_unlock(&a->mu);
    return free_;
}
void jmap_unwire(Acc *a, int temp) {
    pthread_mutex_lock(&a->mu);
    int i = wired_at(a, temp);
    if (i >= 0) vec_del(&a->wired, i);
    pthread_mutex_unlock(&a->mu);
}
void jmap_unwire_told(Acc *a, int temp) { // not one that the server holds back until its time
    pthread_mutex_lock(&a->mu);
    int i = wired_at(a, temp);
    if (i >= 0 && !a->wired.v[i].at) vec_del(&a->wired, i);
    pthread_mutex_unlock(&a->mu);
}
bool engine_on_the_way(int account, int temp) {
    Acc *a = acc_of(account);
    if (!a) return false;
    pthread_mutex_lock(&a->mu);
    bool yes = too_late(a, temp) != TAKEN;
    pthread_mutex_unlock(&a->mu);
    return yes;
}
TakenBack engine_take_back(int account, int temp) {
    Acc *a = acc_of(account);
    if (!a) return TAKEN;
    pthread_mutex_lock(&a->mu);
    TakenBack how = too_late(a, temp);
    if (how == TAKEN) vec_push(&a->taken, temp);
    pthread_mutex_unlock(&a->mu);
    return how;
}
bool engine_withdrawing(int temp) {
    for (int i = 0; i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) {
            const Shadow *s = &accs.v[i]->shadows.v[k];
            if (s->type == OP_WITHDRAW && !s->looked && (s->late || s->temp == temp)) return true; // whose the late ones are, nobody knows any more
        }
    return false;
}
int engine_pending(void) {
    int n = 0;
    for (int i = 0; i < accs.n; i++) for (int k = 0; k < accs.v[i]->shadows.n; k++) n += accs.v[i]->shadows.v[k].counts;
    return n;
}
int engine_account_pending(int id) {
    int n = 0;
    for (int i = 0; i < accs.n; i++) if (accs.v[i]->id == id || accs.v[i]->parent == id)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) n += accs.v[i]->shadows.v[k].type != OP_SEND && accs.v[i]->shadows.v[k].type != OP_DRAFT;
    return n;
}
bool engine_online(void) {
    for (int i = 0; i < accs.n; i++) { const Account *m = account_get(accs.v[i]->id); if (m && m->state == ACC_OK) return true; }
    return false;
}
bool engine_key_full(void) { return engine_locked() && jmap_key_full(); }
bool engine_key_lost(void) { return engine_locked() && jmap_key_lost(); }
bool engine_locked(void) { return jmap_key_answered() && jmap_db_in_memory(local) && !jmap_key_known(); }
void engine_sync(void) {
    for (int i = 0; i < accs.n; i++) {
        Acc *a = accs.v[i];
        pthread_mutex_lock(&a->mu);
        for (int k = 0; k < a->clients.n; k++) http_awake(a->clients.v[k]); // called when the machine wakes up, too: the worker may be waiting on a dead line itself
        a->sync_now = true;
        pthread_cond_signal(&a->wake);
        pthread_mutex_unlock(&a->mu);
    }
}
void engine_want_body(const Email *e) {
    Acc *a = acc_of(e->account);
    if (a) jmap_job_body(a, e->jid);
}
void engine_blob(int account, const char *jid, const char *blob, const char *name, const char *type, BlobFn fn, void *user) {
    (void)jid;
    Acc *a = acc_of(account);
    if (a && blob) jmap_job_blob(a, blob, name, type, fn, user);
    else fn(NULL, 0, tr("This letter is gone."), user);
}
// The beginnings of the pictures in the last letters that were read, one after the other
static struct { u64 key; Buf b; } begins[64];
static int begins_at;
static size_t begins_size; // all of them together: never more than a few letters full of pictures need
static void begin_drop(int i) { begins_size -= begins[i].b.n; buf_free(&begins[i].b); begins[i].b = (Buf){0}, begins[i].key = 0; }
static u64 begin_key(int account, const char *blob, size_t n) { return hash_bytes(blob, n, (u64)account + 1); }
void jmap_begins_add(int account, const char *p, size_t n) {
    enum { HEAD = 2 * sizeof(u32) }; // how long its name is, and how long it is
    for (u32 h[2]; n >= HEAD;) {
        memcpy(h, p, HEAD);
        const size_t all = HEAD + (size_t)h[0] + h[1];
        if (n < all) return;
        enum { MOST = 3 << 20 };
        begin_drop(begins_at);
        for (int i = 1; i < COUNT(begins) && begins_size + h[1] > MOST; i++) begin_drop((begins_at + i) % COUNT(begins)); // the oldest first
        begins[begins_at].key = begin_key(account, p + HEAD, h[0]);
        buf_add(&begins[begins_at].b, p + HEAD + h[0], h[1]);
        begins_size += h[1];
        begins_at = (begins_at + 1) % COUNT(begins);
        p += all, n -= all;
    }
}
bool engine_blob_begin(int account, const char *blob, const void **p, size_t *n) {
    u64 key = begin_key(account, blob, strlen(blob));
    for (int i = 0; i < COUNT(begins); i++) if (begins[i].b.n && begins[i].key == key) { *p = begins[i].b.p, *n = begins[i].b.n; return true; }
    return false;
}
void engine_source(int account, const char *jid, BlobFn fn, void *user) {
    Acc *a = acc_of(account);
    if (a && jid) jmap_job_source(a, jid, fn, user);
    else fn(NULL, 0, tr("This letter is gone."), user);
}
void engine_upload(int account, const void *p, size_t n, const char *type, void (*fn)(const char *, const char *, float, void *), void *user) {
    Acc *a = acc_of(account);
    if (a) jmap_job_upload(a, p, n, type, fn, user);
    else fn(NULL, tr("This account is no longer here."), 0, user);
}
void engine_upload_stop(int account, void *user) {
    Acc *a = acc_of(account);
    if (a) jmap_job_upload_stop(a, user);
}
void engine_import(int account, const void *p, size_t n, const char *box, ImportFn fn, void *user) {
    Acc *a = acc_of(account);
    if (a) jmap_job_import(a, p, n, box, fn, user);
    else fn(NULL, tr("This account is no longer here."), user);
}
void engine_imports_stop(bool (*unwanted)(void *user)) { for (int i = 0; i < accs.n; i++) jmap_jobs_import_stop(accs.v[i], unwanted); }
void engine_remote(const char *url, BlobFn fn, void *user) { jmap_web_remote(url, fn, user); }
void engine_post(const char *url, const char *body, void (*fn)(bool, const char *, void *), void *user) { jmap_web_post(url, body, fn, user); }
void engine_probe(const char *email, const char *server, const char *user, const char *secret, bool token, SetupState *st) {
    Strs hosts = {0};
    accepted_for(email, &hosts);
    jmap_web_probe(email, server, user, secret, token, &hosts, st);
    jmap_strs_free(&hosts);
}
// ── When others are busy ────────────────────────────────────────
static bool names(const char *owner, const char *email) { // a shared account is called "ana" or "ana@x.ge"
    size_t n = strlen(owner);
    return str_ieq(owner, email) || (!strchr(owner, '@') && !strncasecmp(owner, email, n) && email[n] == '@');
}
void jmap_busy_here(int account, const char *email, i64 from, i64 to, BusyFn fn, void *user) {
    enum { MOST = 2000 };
    Vec(Busy) all = {0};
    bool known = false;
    for (int i = 0; i < account_count(); i++) {
        const Account *m = account_at(i), *up = m->parent ? account_get(m->parent) : NULL;
        if (up ? !names(m->email, email) : !belongs(m->id, email)) continue;
        if (up && account && m->parent != account && account_get(account) && !account_get(account)->parent) continue; // another server's "ana"
        for (int c = 0; c < cal_count(); c++) known |= cal_at(c)->account == m->id;
        if (!known) continue;
        Occurrence *o = xmalloc(MOST * sizeof *o);
        int n = cal_range(from, to, o, MOST);
        for (int k = 0; k < n; k++) {
            const CalEvent *e = event_get(o[k].event);
            const Calendar *c = e ? cal_get(e->calendar) : NULL;
            if (!c || c->account != m->id || !e->busy || e->cancelled || e->my_status == 2) continue;
            vec_push(&all, ((Busy){MAX(o[k].start, from), MIN(o[k].end, to), 0}));
        }
        free(o);
    }
    fn(email, all.v, all.n, known, user);
    vec_free(&all);
}
void mail_busy(int account, const char *email, i64 from, i64 to, BusyFn fn, void *user) {
    if (!email || to <= from) { fn(email ? email : "", NULL, 0, false, user); return; }
    Acc *best = NULL;
    for (int i = 0; i < accs.n && !engine_is_demo(); i++) {
        const Account *m = account_get(accs.v[i]->id);
        if (!m || !m->can_busy || m->state != ACC_OK || (account && accs.v[i]->id != account)) continue;
        if (!best || belongs(m->id, email)) best = accs.v[i];
    }
    if (best) jmap_job_busy(best, email, from, to, fn, user);
    else jmap_busy_here(account, email, from, to, fn, user);
}

bool cal_may_share(int calendar) {
    const Calendar *c = cal_get(calendar);
    const Account *m = c ? account_get(c->account) : NULL;
    return m && m->can_share && c->may_share && c->jid && *c->jid != '#';
}
void cal_share(int calendar, const char *who, int may, ShareFn fn, void *user) {
    const Calendar *c = cal_get(calendar);
    const Account *m = c ? account_get(c->account) : NULL;
    Acc *a = c ? acc_of(c->account) : NULL;
    if (!a || !cal_may_share(calendar)) fn(NULL, 0, tr("This calendar cannot be shared."), user);
    else if (m->state != ACC_OK) fn(NULL, 0, tr("There is no connection to the server right now."), user);
    else jmap_job_share(a, c->jid, who, may, fn, user);
}
void cal_shares(int calendar, ShareFn fn, void *user) { cal_share(calendar, NULL, 0, fn, user); }

// ── The cache ───────────────────────────────────────────────────
void mail_cache_limit(u64 bytes) {
    jmap_cache_limit(bytes);
    if (started && !engine_is_demo()) jmap_web_trim();
}
u64 mail_cache_size(void) { return jmap_cache_size(); }

atomic_int jmap_watched; // the account whose mailbox is open
void engine_watch(int account) {
    if (atomic_exchange(&jmap_watched, account) == account) return;
    Acc *a = acc_of(account);
    if (!a || !a->parent) return;
    pthread_mutex_lock(&a->mu);
    a->look_now = true;
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}
void jmap_unsure(Acc *a, const char *jid) {
    pthread_mutex_lock(&a->mu);
    if (!jmap_strs_has(&a->unsure, jid)) jmap_strs_add(&a->unsure, jid);
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}
void engine_unsure(int account, const char *jid) {
    Acc *a = acc_of(account);
    if (a) jmap_unsure(a, jid);
}
void engine_older(int account, const char *box) {
    Acc *a = acc_of(account);
    if (!a || (box && *box == '#')) return;
    pthread_mutex_lock(&a->mu);
    bool there = false;
    for (int i = 0; i < a->older.n; i++) there |= str_eq(a->older.v[i], box);
    if (!there) jmap_strs_add(&a->older, box ? box : "");
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}
void engine_search(int account, const char *query, int token) {
    Acc *a = acc_of(account);
    if (!a) { model_search_result(token, account, NULL, 0, true); return; }
    char *filter = jmap_search_filter(account, query);
    if (!filter) { model_search_result(token, account, NULL, 0, true); return; }
    pthread_mutex_lock(&a->mu);
    free(a->query);
    a->query = filter;
    a->query_token = token;
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}

// ── Kept locally ────────────────────────────────────────────────
typedef struct { int account; u64 key; Rec *rec; } Found;
static Vec(Found) found; // ops of the last run, until their account is there
static void find_op(const char *key, const char *json, size_t n, void *user) {
    (void)user;
    int account;
    unsigned long long k;
    if (sscanf(key, "op/%d/%llu", &account, &k) != 2) return;
    Rec *r = jmap_rec_read(json, n);
    if (r) vec_push(&found, ((Found){account, k, r}));
}
typedef struct { int account; i64 at; char *ref, *jid; } Name;
static Vec(Name) called; // what "#17" became in the runs before, likewise
static void find_name(const char *key, const char *v, size_t n, void *user) {
    (void)user;
    int account;
    const char *ref = strchr(key, '#');
    char *line = xstrndup(v, n), *jid = strchr(line, ' ');
    if (ref && jid && sscanf(key, "op-ref/%d/", &account) == 1) vec_push(&called, ((Name){account, atoll(line), xstrdup(ref), xstrdup(jid + 1)}));
    free(line);
}
typedef struct { int account; char *id; bool letter; } Sub;
static Vec(Sub) subs; // submissions of the runs before that are still to be deleted on the server, and letters
static void sub_key(int account, const char *id, char out[600]) { snprintf(out, 600, "op-sub/%d/%.500s", account, id); }
static void find_sub(const char *key, const char *v, size_t n, void *user) {
    (void)v; (void)n;
    int account, at = 0;
    if (sscanf(key, user ? "op-gone/%d/%n" : "op-sub/%d/%n", &account, &at) == 1 && at && key[at]) vec_push(&subs, ((Sub){account, xstrdup(key + at), user != NULL}));
}
// Letters of our own making that have to go from the server: older versions, copies for Bcc. The server could not do it when it was
// asked to ("serverUnavailable"), and the op that made them is over
static void litter_key(int account, const char *id, char out[600]) { snprintf(out, 600, "op-gone/%d/%.500s", account, id); }
void jmap_litter_add(Acc *a, const char *id) {
    char key[600];
    if (!id || !*id || *id == '#' || jmap_strs_has(&a->litter, id)) return;
    jmap_strs_add(&a->litter, id);
    a->litter_at = MAX(a->litter_at, now_s() + 3);
    litter_key(a->id, id, key);
    jmap_db_put(local, key, "1", 1);
}
void jmap_litter_gone(Acc *a, const char *id) {
    char key[600];
    litter_key(a->id, id, key);
    for (int i = a->litter.n; i-- > 0;) if (str_eq(a->litter.v[i], id)) { free(a->litter.v[i]); vec_del(&a->litter, i); }
    jmap_db_del(local, key);
}
void jmap_names_forget(Acc *a) {
    char key[600];
    jmap_litter_adopt(a);
    while (a->litter.n) { char *id = xstrdup(a->litter.v[0]); jmap_litter_gone(a, id); free(id); }
    pthread_mutex_lock(&a->mu);
    Strs mine = {0};
    Vec(Ref) refs = {0};
    for (int i = 0; i < a->mine.n; i++) vec_push(&mine, a->mine.v[i]);
    a->mine.n = 0;
    for (int i = a->refs.n; i-- > 0;) if (*a->refs.v[i].jid != '#') { vec_push(&refs, a->refs.v[i]); vec_del(&a->refs, i); } // "#17" for "#25" says only that both are the same draft
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < mine.n; i++) sub_key(a->id, mine.v[i], key), jmap_db_del(local, key);
    for (int i = 0; i < refs.n; i++) {
        if (ref_lasts(refs.v[i].ref)) ref_key(a->id, refs.v[i].ref, key), jmap_db_del(local, key);
        free(refs.v[i].ref); free(refs.v[i].jid);
    }
    jmap_strs_free(&mine);
    vec_free(&refs);
}
void jmap_run_whose(Acc *a, Post *p) { if (a) snprintf(a->whose_seen, sizeof a->whose_seen, "%s", p->a); }
void jmap_litter_adopt(Acc *a) { // on the worker, whose list it is
    Strs late = {0};
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->litter_late.n; i++) vec_push(&late, a->litter_late.v[i]);
    a->litter_late.n = 0;
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < late.n; i++) if (jmap_strs_has(&a->litter, late.v[i])) free(late.v[i]); else vec_push(&a->litter, late.v[i]);
    vec_free(&late);
}
void jmap_sub_over(Acc *a, const char *id) {
    if (!id || !*id || *id == '?') return;
    for (int i = 0; i < a->held.n; i++) if (str_eq(a->held.v[i].id, id)) return; // its time comes later
    pthread_mutex_lock(&a->mu);
    bool there = jmap_strs_has(&a->mine, id);
    if (!there) jmap_strs_add(&a->mine, id);
    pthread_mutex_unlock(&a->mu);
    char key[600];
    sub_key(a->id, id, key);
    if (!there) jmap_db_put(local, key, "1", 1);
}
void jmap_sub_forget(Acc *a, const char *id) {
    char key[600];
    sub_key(a->id, id, key);
    pthread_mutex_lock(&a->mu);
    for (int i = a->mine.n; i-- > 0;) if (str_eq(a->mine.v[i], id)) { free(a->mine.v[i]); vec_del(&a->mine, i); }
    pthread_mutex_unlock(&a->mu);
    jmap_db_del(local, key);
}
static void names_adopt(Acc *a, bool idle) {
    pthread_mutex_lock(&a->mu);
    for (int i = subs.n; i-- > 0;) if (subs.v[i].account == a->id) { if (subs.v[i].letter) vec_push(&a->litter_late, subs.v[i].id); else if (jmap_strs_has(&a->mine, subs.v[i].id)) free(subs.v[i].id); else vec_push(&a->mine, subs.v[i].id); vec_del(&subs, i); }
    pthread_mutex_unlock(&a->mu);
    enum { KEEP_DAYS = 60 };
    for (int i = 0; i < called.n;) {
        Name *x = &called.v[i];
        if (x->account != a->id) { i++; continue; }
        bool known = idle && x->at < time(NULL) - (i64)KEEP_DAYS * 86400; // nothing waits that could say it
        if (known) { char key[80]; ref_key(a->id, x->ref, key); jmap_db_del(local, key); }
        pthread_mutex_lock(&a->mu);
        for (int k = 0; k < a->refs.n; k++) known |= str_eq(a->refs.v[k].ref, x->ref);
        if (!known) vec_push(&a->refs, ((Ref){x->ref, x->jid}));
        pthread_mutex_unlock(&a->mu);
        if (known) { free(x->ref); free(x->jid); }
        vec_del(&called, i);
    }
}
static int by_key(const void *x, const void *y) { return (((const Found *)x)->key > ((const Found *)y)->key) - (((const Found *)x)->key < ((const Found *)y)->key); }
// The keyring may take its time, and may want its password first. So everything
// begins in memory; a thread asks, and what lies on the disk joins in when it is open.
// Where nothing was kept yet, nobody is asked before there is an account.
static pthread_t opener;
static bool opening;
static atomic_bool answered, quitting;
static atomic_int run_no; // news of the keyring from an earlier run must not be taken for that of this one
bool jmap_key_answered(void) { return atomic_load(&answered); }
static void run_answered(Acc *none, Post *p) {
    (void)none;
    if (p->num != atomic_load(&run_no)) return;
    atomic_store(&answered, true); // here and not in the thread: what an earlier run left to do has its place in the queue by now
    for (int i = 0; i < accs.n; i++) {
        pthread_mutex_lock(&accs.v[i]->mu);
        pthread_cond_signal(&accs.v[i]->wake);
        pthread_mutex_unlock(&accs.v[i]->mu);
    }
    model_changed(CH_ACCOUNTS);
}
static void *open_main(void *user) {
    (void)user;
    jmap_unlock_local(true, &quitting);
    Post *p = jmap_post_new(NULL, run_answered);
    p->num = atomic_load(&run_no);
    jmap_post_send(p);
    return NULL;
}
static void on_keyring(void *user) { // it came, or the person unlocked it: what waits for it need not wait longer
    (void)user;
    for (int i = 0; i < accs.n; i++) {
        pthread_mutex_lock(&accs.v[i]->mu);
        accs.v[i]->keyring = true;
        pthread_cond_signal(&accs.v[i]->wake);
        pthread_mutex_unlock(&accs.v[i]->mu);
    }
}
static void open_files(void) {
    if (opening || jmap_key_answered()) return;
    opening = !pthread_create(&opener, NULL, open_main, NULL);
    if (!opening) open_main(NULL);
}
static Db *local_db(void) {
    if (!local) {
        dir_cache(); // these remember their path at the first call: here, before there are other threads
        dir_config();
        atomic_store(&quitting, false);
        atomic_store(&answered, false);
        local = jmap_db_memory("local");
        jmap_db_early(local, "op"); // what waits to be sent survives a crash even before the keyring answers
        if (jmap_anything_kept()) open_files();
    }
    return local;
}
static void close_files(void) {
    atomic_store(&quitting, true);
    if (opening) pthread_join(opener, NULL);
    opening = false;
    atomic_fetch_add(&run_no, 1);
    atomic_store(&answered, false);
    jmap_db_close(local);
    local = NULL;
    for (int i = 0; i < found.n; i++) jmap_rec_free(found.v[i].rec); // of accounts that are not in the list
    vec_free(&found);
    for (int i = 0; i < called.n; i++) { free(called.v[i].ref); free(called.v[i].jid); }
    vec_free(&called);
    for (int i = 0; i < subs.n; i++) free(subs.v[i].id);
    vec_free(&subs);
}
// The end of all threads and files, on a thread of its own: a disk that hangs keeps whoever writes to it, for as long as it likes
static pthread_mutex_t end_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t end_cv = PTHREAD_COND_INITIALIZER;
static bool ending;
double jmap_end_wait = 5; // seconds
static bool ended(double seconds) { // INFINITY: however long it takes
    double till = now_s() + seconds;
    pthread_mutex_lock(&end_mu);
    while (ending && now_s() < till) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec += 1;
        if (till - now_s() < 1) { t.tv_sec--; t.tv_nsec += (long)((till - now_s()) * 1e9); if (t.tv_nsec >= 1000000000) t.tv_nsec -= 1000000000, t.tv_sec++; if (t.tv_nsec < 0) t.tv_nsec = 0; }
        pthread_cond_timedwait(&end_cv, &end_mu, &t);
    }
    bool yes = !ending;
    pthread_mutex_unlock(&end_mu);
    return yes;
}
Db *jmap_ops_db(void) { return local; }
enum { SEALED_DAYS = 60 };
void engine_sealed(const char *mark) {
    char key[60], now[24];
    snprintf(key, sizeof key, "op-sealed/%.40s", mark);
    snprintf(now, sizeof now, "%lld", (long long)time(NULL));
    if (!ended(0)) return;
    jmap_db_put(local_db(), key, now, strlen(now));
    jmap_db_commit(local, false);
}
bool engine_was_sealed(const char *mark) {
    char key[60];
    Buf b = {0};
    snprintf(key, sizeof key, "op-sealed/%.40s", mark);
    bool yes = local && ended(0) && jmap_db_get(local, key, &b);
    buf_free(&b);
    return yes;
}
static void find_sealed(const char *key, const char *v, size_t n, void *user) {
    char at[24];
    snprintf(at, sizeof at, "%.*s", (int)MIN(n, sizeof at - 1), v);
    if (atoll(at) < time(NULL) - (i64)SEALED_DAYS * 86400) jmap_strs_add(user, key);
}
void engine_save_blob(const char *key, const char *json) {
    if (engine_is_demo() || !ended(0)) return;
    Db *s = local_db();
    if (json && *heard && str_eq(key, "outbox")) { // both or neither: the outbox as it was, without the news, would call a letter sent that did not go (578)
        jmap_db_together(s, true);
        jmap_db_put(s, key, json, strlen(json));
        jmap_db_del(s, heard);
        jmap_db_together(s, false);
        *heard = 0;
        return;
    }
    if (json) jmap_db_put(s, key, json, strlen(json)); else jmap_db_del(s, key);
    jmap_db_commit(s, false);
}
char *engine_load_blob(const char *key) {
    if (engine_is_demo() || !ended(0)) return NULL;
    Buf b = {0};
    if (jmap_db_get(local_db(), key, &b)) return b.p ? b.p : xstrdup("");
    buf_free(&b);
    return NULL;
}

// ── The list of accounts ────────────────────────────────────────
static const char *accounts_path(void) {
    static char p[1100];
    snprintf(p, sizeof p, "%s/accounts.json", dir_data());
    return p;
}
static void accounts_save(void) {
    JW w = {0};
    jw_obj(&w);
    jw_kint(&w, "next", next_id);
    jw_key(&w, "accounts");
    jw_arr(&w);
    for (int i = 0; i < accs.n; i++) {
        const Acc *a = accs.v[i];
        jw_obj(&w);
        jw_kint(&w, "id", a->id); jw_kstr(&w, "email", a->email); jw_kstr(&w, "name", a->name); jw_kstr(&w, "url", a->url);
        jw_key(&w, "hosts");
        jw_arr(&w);
        for (int k = 0; k < a->hosts.n; k++) jw_str(&w, a->hosts.v[k]);
        jw_end_arr(&w);
        jw_kstr(&w, "user", a->user); jw_kbool(&w, "token", a->cred->token); jw_kbool(&w, "oauth", a->cred->oauth); jw_kint(&w, "color", a->color);
        if (a->parent) { jw_kint(&w, "parent", a->parent); jw_kstr(&w, "account", a->jid); }
        if (a->without.n) {
            jw_key(&w, "without");
            jw_arr(&w);
            for (int k = 0; k < a->without.n; k++) jw_str(&w, a->without.v[k]);
            jw_end_arr(&w);
        }
        jw_end_obj(&w);
    }
    jw_end_arr(&w);
    jw_end_obj(&w);
    if (!write_file(accounts_path(), w.b.p, w.b.n, 0600)) log_msg("engine: cannot write %s", accounts_path());
    buf_free(&w.b);
}
static Acc *acc_new(int id, const char *email, const char *name, const char *url, const char *user, u32 color, Cred *cred) { // takes cred
    Acc *a = xcalloc(1, sizeof *a);
    a->id = id;
    a->gen = ++last_gen;
    a->email = xstrdup(email); a->name = xstrdup(name); a->url = xstrdup(url); a->user = xstrdup(user);
    a->login = xstrdup(email);
    a->cred = cred;
    a->color = color;
    pthread_mutex_init(&a->mu, NULL);
    pthread_condattr_t mono; // waits must not depend on the clock on the wall
    pthread_condattr_init(&mono);
    pthread_condattr_setclock(&mono, CLOCK_MONOTONIC);
    pthread_cond_init(&a->wake, &mono);
    pthread_cond_init(&a->slot, &mono);
    pthread_cond_init(&a->job, &mono);
    pthread_condattr_destroy(&mono);
    return a;
}
static void acc_host(Acc *a) { // the one in its address is always among them
    char *plain = strstr(a->url, "://") ? xstrdup(a->url) : NULL;
    Url u;
    if (!plain && *a->url) { Buf b = {0}; buf_fmt(&b, "https://%s", a->url); free(a->url); a->url = b.p; plain = xstrdup(a->url); }
    if (plain && url_parse(plain, &u)) {
        bool there = false;
        for (int i = 0; i < a->hosts.n; i++) there |= str_ieq(a->hosts.v[i], u.host);
        if (!there) jmap_strs_add(&a->hosts, u.host);
        url_free(&u);
    }
    free(plain);
}
static int rec_by_key(const void *x, const void *y) {
    u64 a = (*(Rec *const *)x)->key, b = (*(Rec *const *)y)->key;
    return (a > b) - (a < b);
}
static int shadow_by_key(const void *x, const void *y) { return (((const Shadow *)x)->key > ((const Shadow *)y)->key) - (((const Shadow *)x)->key < ((const Shadow *)y)->key); }
static void adopt(Acc *a) { // what the last run did not get done
    bool any = false;
    for (int i = 0; i < found.n; i++) any |= found.v[i].account == a->id;
    names_adopt(a, !any);
    for (int i = 0; i < found.n; i++) if (found.v[i].account == a->id) jmap_refs_in(a, found.v[i].rec); // before anybody sees them
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < found.n;) {
        if (found.v[i].account != a->id) { i++; continue; }
        Rec *r = found.v[i].rec;
        r->key = found.v[i].key;
        r->uid = ++last_uid;
        r->op->account = a->id;
        r->late = true;
        jmap_rec_due(r, jmap_rec_files(r));
        // Early builds put ids of other accounts into some ops (an older draft, what a letter answers).
        // Where there never was more than one account they are ours. Else no letter is deleted on their word: an older
        // version of a draft may stay. The rest is looked at before it is used (jmap_ops_take, jmap_run_send)
        if (accs.n == 1 && next_id == 2) r->own = true;
        if (!r->own) jmap_strs_free(&r->replaces);
        if (!r->refusal) shadow_add(a, r); // else things are as the server has them
        if (r->op->type == OP_SEND && !r->refusal && (r->tried || r->submission || r->some || jmap_begun(r))) vec_push(&a->wired, ((Wired){r->op->temp, 0}));
        else if (r->op->type == OP_SEND && model_undone(r->op->temp)) vec_push(&a->taken, r->op->temp); // the run ended between the word and the order: that comes from model_outgoing
        vec_push(&a->incoming, r);
        vec_del(&found, i);
    }
    if (a->incoming.n) qsort(a->incoming.v, (size_t)a->incoming.n, sizeof *a->incoming.v, rec_by_key); // the older ones first
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
    if (a->shadows.n) qsort(a->shadows.v, (size_t)a->shadows.n, sizeof *a->shadows.v, shadow_by_key); // the last word is laid on top
    if (a->loaded) show_waiting(a);
}
// What has been sent, or refused, while nobody was there any more to hear it
typedef struct { int temp; Sent how; char *key, *why; bool partly; char *jid; } News;
static void find_news(const char *key, const char *json, size_t n, void *user) {
    Vec(News) *all = user;
    int account, temp;
    if (sscanf(key, "op-sent/%d/%d", &account, &temp) != 2) return;
    Arena arena = {0};
    const Json *j = json_parse(&arena, json, n);
    const char *why = json_str(j, "why");
    vec_push(all, ((News){temp, json_bool(j, "doubt", false) ? SENT_DOUBT : json_bool(j, "ok", false) ? SENT_YES : SENT_NO, xstrdup(key), why ? xstrdup(why) : NULL, json_bool(j, "partly", false), json_str(j, "email") ? xstrdup(json_str(j, "email")) : NULL}));
    arena_free(&arena);
}
// It was taken back, and that order lies behind it in the queue: the outbox hears nothing of it, or it would stand there for good and call it sent
static bool called_off(int account, const Rec *r) {
    for (int i = 0; i < found.n && !r->tried && !r->submission && !r->some && !jmap_begun(r); i++)
        if (found.v[i].account == account && found.v[i].rec->op->type == OP_UNSEND && found.v[i].rec->op->temp == r->op->temp) return true;
    return false;
}
// The key came late: what lay on the disk all the time joins in
void jmap_run_unlocked(Acc *none, Post *p) {
    (void)none;
    if (!started || !local || p->num != atomic_load(&run_no)) return;
    Vec(News) news = {0};
    Buf last = {0};
    if (jmap_db_get(local, "op-last", &last)) jmap_key_floor(strtoull(last.p, NULL, 10));
    buf_free(&last);
    jmap_db_each(local, "op/", find_op, NULL);
    jmap_db_each(local, "op-ref/", find_name, NULL);
    jmap_db_each(local, "op-sub/", find_sub, NULL);
    jmap_db_each(local, "op-gone/", find_sub, &subs);
    Strs old = {0};
    jmap_db_each(local, "op-sealed/", find_sealed, &old);
    jmap_db_each(local, "op-posted/", find_sealed, &old);
    for (int i = 0; i < old.n; i++) jmap_db_del(local, old.v[i]);
    jmap_strs_free(&old);
    jmap_db_each(local, "op-sent/", find_news, &news);
    Backs backs = {0};
    jmap_db_each(local, "op-posted/", find_back, &backs);
    Strs doubts = {0};
    jmap_db_each(local, "op-doubt/", find_doubt, &doubts);
    jmap_db_loaded(local);
    for (int i = 0; i < found.n;) { // those made since the start are on their way already
        bool known = false;
        for (int k = 0; k < accs.n; k++) {
            Acc *a = accs.v[k];
            for (int x = 0; x < a->shadows.n; x++) known |= a->shadows.v[x].key == found.v[i].key;
            pthread_mutex_lock(&a->mu);
            for (int x = 0; x < a->refused.n; x++) known |= a->refused.v[x]->key == found.v[i].key;
            pthread_mutex_unlock(&a->mu);
        }
        if (known) { jmap_rec_free(found.v[i].rec); vec_del(&found, i); } else i++;
    }
    for (int i = 0; i < found.n;) { // it did not go, or nobody knows, and the run ended between that news and the forgetting of the order: the order is over. Else the letter goes by itself while the outbox calls it failed, or stands there twice after "Send again" (585)
        Rec *r = found.v[i].rec;
        Acc *a = acc_of(found.v[i].account);
        char key[600];
        bool over = false;
        for (int k = 0; k < news.n; k++) over |= news.v[k].temp == r->op->temp && news.v[k].how != SENT_YES;
        if (!over || !a || (r->op->type != OP_SEND && r->op->type != OP_FILED)) { i++; continue; }
        r->key = found.v[i].key;
        jmap_db_together(local, true);
        if (r->email_jid && *r->email_jid != '#') { // its draft goes, as after every one in doubt, if it still is one
            litter_key(a->id, r->email_jid, key);
            jmap_db_put(local, key, "1", 1);
            vec_push(&subs, ((Sub){a->id, xstrdup(r->email_jid), true}));
        }
        snprintf(key, sizeof key, "op/%d/%llu", a->id, (unsigned long long)r->key);
        jmap_db_del(local, key);
        jmap_db_together(local, false);
        jmap_rec_forget(a, r); // and its files
        jmap_rec_free(r);
        vec_del(&found, i);
    }
    if (found.n) qsort(found.v, (size_t)found.n, sizeof *found.v, by_key);
    for (int i = 0; i < found.n; i++) { // every number that still means something, before a new one is given out
        const Rec *r = found.v[i].rec;
        model_temp_used(r->op->temp); model_temp_used(-r->draft_id);
        for (int k = 0; k < r->op->n; k++) if (*r->op->jids[k] == '#') model_temp_used(atoi(r->op->jids[k] + 1));
    }
    for (int i = 0; i < called.n; i++) model_temp_used(atoi(called.v[i].ref + (str_starts(called.v[i].ref, "#draft") ? 6 : 1)));
    for (int i = 0; i < news.n; i++) model_temp_used(news.v[i].temp);
    typedef struct { int account, temp; i64 made, when; Draft d; char *answers, *forwards; bool begun; } Going;
    Vec(Going) going = {0}; // copies: the workers have the ops from the next line on
    Vec(int) off = {0};
    for (int i = 0; i < found.n; i++) {
        const Rec *r = found.v[i].rec;
        if (r->op->type != OP_SEND || !r->op->draft || r->op->temp <= 0) continue;
        if (called_off(found.v[i].account, r)) { vec_push(&off, r->op->temp); continue; }
        Going g = {found.v[i].account, r->op->temp, r->made, r->send_at, {0}, r->answers ? xstrdup(r->answers) : NULL, r->forwards ? xstrdup(r->forwards) : NULL, jmap_begun(r)};
        JW w = {0};
        jw_obj(&w); draft_put(&w, r->op->draft, false); jw_end_obj(&w);
        Arena arena = {0};
        draft_take(json_parse(&arena, w.b.p, w.b.n), &g.d);
        g.d.send_at = str_eq(r->op->name, "later") ? r->send_at : 0;
        arena_free(&arena);
        buf_free(&w.b);
        vec_push(&going, g);
    }
    Strs kept = {0}; // the kept files that something names: see jmap_kept_name and jmap_finished_name
    for (int i = 0; i < found.n; i++) {
        const Draft *d = found.v[i].rec->op->draft;
        for (int k = -1; d && k < d->files.n; k++) {
            char name[80];
            snprintf(name, sizeof name, "%d/%llu/%d", found.v[i].account, (unsigned long long)found.v[i].key, k);
            jmap_strs_add(&kept, name);
            if (k >= 0 && *d->letter) kept_back_name(d->letter, d->rev, k, name), jmap_strs_add(&kept, name);
            if (k >= 0 && d->files.v[k].blob && str_starts(d->files.v[k].blob, KEPT_BLOB)) jmap_strs_add(&kept, d->files.v[k].blob + strlen(KEPT_BLOB));
        }
    }
    for (int i = 0; i < doubts.n; i++) {
        int account, temp;
        char name[80];
        if (sscanf(doubts.v[i], "op-doubt/%d/%d", &account, &temp) == 2) jmap_finished_name(account, temp, name), jmap_strs_add(&kept, name);
    }
    for (int i = 0; i < accs.n; i++) adopt(accs.v[i]);
    for (int i = 0; i < accs.n; i++) { // what is done from now on, without a connection too, means what lies on the disk
        Acc *a = accs.v[i];
        char key[40];
        Buf b = {0};
        snprintf(key, sizeof key, "op-whose/%d", a->id);
        if (!*a->whose_seen && jmap_db_get(local, key, &b) && b.n > 17) snprintf(a->whose_seen, sizeof a->whose_seen, "%.16s", b.p);
        buf_free(&b);
    }
    model_kept_again();
    // The outbox says so itself, unless the power went before that was certain: it would wait there without an order, and count as sent (578)
    for (int i = 0; i < off.n; i++) model_called_off(off.v[i]);
    vec_free(&off);
    for (int i = 0; i < going.n; i++) {
        Going *g = &going.v[i];
        if (account_get(g->account)) model_outgoing(g->account, g->temp, &g->d, g->made, g->when, g->answers, g->forwards);
        if (g->begun) model_begun(g->temp);
        draft_free(&g->d); free(g->answers); free(g->forwards);
    }
    vec_free(&going);
    for (int i = 0; i < news.n; i++) { // now that the outbox is there
        if (news.v[i].partly) model_partly(news.v[i].temp, news.v[i].jid);
        tell_sent(news.v[i].key, news.v[i].temp, news.v[i].how, news.v[i].why);
        free(news.v[i].jid);
        free(news.v[i].key);
        free(news.v[i].why);
    }
    for (int i = 0; i < doubts.n; i++) { // the program ended just when a letter had left the outbox: nobody asks for its finished message any more
        int account, temp;
        if (sscanf(doubts.v[i], "op-doubt/%d/%d", &account, &temp) == 2 && !outbox_knows(temp)) engine_finished_gone(account, temp);
    }
    jmap_strs_free(&doubts);
    if (news.n) jmap_db_commit(local, false);
    vec_free(&news);
    for (int i = 0; i < backs.n; i++) for (int k = 0; k < backs.v[i].files && (backs.v[i].back || mail_outbox_has(backs.v[i].letter)); k++) { // it is open again, or can still be taken back
        char name[80];
        kept_back_name(backs.v[i].letter, backs.v[i].sent, k, name), jmap_strs_add(&kept, name);
    }
    vec_free(&backs);
    jmap_kept_sweep(local, (const char *const *)kept.v, kept.n); // last of all: the ops and the outbox have been read
    jmap_strs_free(&kept);
    model_changed(CH_SETTINGS | CH_OUTBOX);
}
static atomic_bool afresh;
void engine_start_afresh(void) { atomic_store(&afresh, true); engine_sync(); }
bool jmap_unlock_local(bool may_ask, const atomic_bool *stop) { // on a worker or the opener; false: still locked
    if (!jmap_db_in_memory(local)) return true;
    if (atomic_exchange(&afresh, false)) jmap_key_afresh(stop);
    else if (!may_ask && !secret_unlocked()) return false;
    if (jmap_db_unlock(local, "op", stop)) {
        Post *p = jmap_post_new(NULL, jmap_run_unlocked);
        p->num = atomic_load(&run_no);
        jmap_post_send(p);
    }
    return !jmap_db_in_memory(local);
}
static void acc_start(Acc *a) {
    Account *m = model_account(a->id, a->email);
    static bool listening;
    if (!listening) sys_on_keyring(on_keyring, NULL);
    listening = true;
    if (*a->name) set_text(&m->name, a->name);
    if (a->color) m->color = a->color; else a->color = m->color;
    m->parent = a->parent;
    m->oauth = a->cred->oauth;
    m->state = ACC_CONNECTING;
    set_text(&m->error, NULL), m->told = m->news = false;
    set_text(&a->refusal_said, NULL);
    vec_push(&accs, a);
    open_files();
    adopt(a);
    a->has_worker = !pthread_create(&a->worker, NULL, jmap_worker_main, a);
    if (!a->has_worker) { a->worker_done = true; m->state = ACC_ERROR; set_text(&m->error, tr("The computer is short of memory. Close some programs and start Fosta again.")); }
}
// Ends its threads. Blocks until they are done, which is at once when nothing hangs
static void acc_interrupt(Acc *a) {
    pthread_mutex_lock(&a->mu);
    atomic_store(&a->stop, true);
    for (int i = 0; i < a->clients.n; i++) http_abort(a->clients.v[i]);
    pthread_cond_broadcast(&a->wake);
    pthread_cond_broadcast(&a->slot);
    pthread_cond_broadcast(&a->job);
    pthread_mutex_unlock(&a->mu);
}
static void nap(void) { nanosleep(&(struct timespec){0, 5000000}, NULL); }
void jmap_acc_quiet(Acc *a) { // stops its threads and waits for them
    // An abort can fall between two calls of a thread; so until each one has seen it
    for (;;) {
        acc_interrupt(a);
        pthread_mutex_lock(&a->mu);
        bool done = (!a->has_worker || a->worker_done) && (!a->has_push || a->push_done) && !a->clients.n;
        pthread_mutex_unlock(&a->mu);
        if (done) break;
        nap();
    }
    if (a->has_worker) pthread_join(a->worker, NULL);
    if (a->has_push) pthread_join(a->push, NULL);
    for (int i = 0; i < a->threads; i++) pthread_join(a->pool[i], NULL);
    a->has_worker = a->has_push = false;
    a->threads = 0;
}
static void acc_end(Acc *a, bool tell) { // tell: the program goes on
    jmap_acc_quiet(a);
    if (a->prev) acc_end(a->prev, tell);
    jmap_jobs_free(a, tell);
    jmap_db_close(a->store);
    jmap_session_drop(a->ses);
    jmap_cred_drop(a->cred);
    jmap_strs_free(&a->without); jmap_strs_free(&a->again);
    for (int i = 0; i < a->moved.n; i++) free(a->moved.v[i].json);
    vec_free(&a->moved);
    for (int i = 0; i < a->arrived.n; i++) { free(a->arrived.v[i].blob); free(a->arrived.v[i].err); buf_free(&a->arrived.v[i].data); }
    vec_free(&a->arrived);
    char *all[] = {a->email, a->name, a->url, a->user, a->login, a->jid, a->why, a->query, a->ignored_state, a->my_url, a->my_user, a->whose, a->refusal_said};
    for (int i = 0; i < COUNT(all); i++) free(all[i]);
    for (int i = 0; i < T_COUNT; i++) { free(a->pushed[i]); free(a->state[i]); jmap_set_free(&a->known[i]); }
    for (int i = 0; i < a->incoming.n; i++) jmap_rec_free(a->incoming.v[i]);
    for (int i = 0; i < a->refused.n; i++) jmap_rec_free(a->refused.v[i]);
    for (int i = 0; i < a->ops.n; i++) jmap_rec_free(a->ops.v[i]);
    for (int i = 0; i < a->boxes.n; i++) { Box *b = &a->boxes.v[i]; free(b->jid); free(b->name); free(b->role); free(b->parent); }
    for (int i = 0; i < a->held.n; i++) { free(a->held.v[i].email); free(a->held.v[i].id); }
    for (int i = 0; i < a->refs.n; i++) { free(a->refs.v[i].ref); free(a->refs.v[i].jid); }
    jmap_set_free(&a->uids); jmap_set_free(&a->uid_of); jmap_set_free(&a->photos); jmap_set_free(&a->shown); jmap_set_free(&a->looked); jmap_set_free(&a->nothing); jmap_set_free(&a->buried); jmap_strs_free(&a->reread); jmap_strs_free(&a->unsure); jmap_strs_free(&a->gone_boxes); jmap_strs_free(&a->mine); jmap_strs_free(&a->litter); jmap_strs_free(&a->litter_late); vec_free(&a->taken); vec_free(&a->wired); jmap_uploads_forget(a); vec_free(&a->ups);
    for (int i = 0; i < a->shadows.n; i++) shadow_free(&a->shadows.v[i]);
    vec_free(&a->gens); vec_free(&a->incoming); vec_free(&a->refused); vec_free(&a->ops); vec_free(&a->boxes); vec_free(&a->held); vec_free(&a->refs);
    vec_free(&a->shadows); vec_free(&a->clients); vec_free(&a->jobs); vec_free(&a->uploading); vec_free(&a->unwanted);
    for (int i = 0; i < a->principals.n; i++) { free(a->principals.v[i].ref); free(a->principals.v[i].jid); }
    vec_free(&a->principals);
    jmap_strs_free(&a->hosts); jmap_strs_free(&a->older); jmap_strs_free(&a->fill.todo); jmap_strs_free(&a->fill.recheck); jmap_strs_free(&a->prefetch); jmap_strs_free(&a->exceptions);
    jmap_set_free(&a->fill.seen);
    pthread_cond_destroy(&a->wake); pthread_cond_destroy(&a->slot); pthread_cond_destroy(&a->job);
    pthread_mutex_destroy(&a->mu);
    free(a);
}
void jmap_acc_end_prev(Acc *a) { if (a->prev) { acc_end(a->prev, true); a->prev = NULL; } }

static char *secret_name(const char *email, int id) {
    Buf b = {0};
    buf_fmt(&b, "%s/%d", email, id);
    return b.p;
}
static void acc_under(Acc *a, const Acc *up, const char *jid) { // it hangs on this one, and is that account in its session
    a->parent = up->id;
    set_text(&a->login, up->login);
    a->jid = xstrdup(jid);
}
void engine_start(void) {
    if (started || engine_is_demo()) return;
    ended(INFINITY); // the last run may still wait for its disk
    started = true;
    local_db();
    Buf b = {0};
    Arena arena = {0};
    if (read_file(accounts_path(), &b)) {
        const Json *j = json_parse(&arena, b.p, b.n), *list = json_get(j, "accounts");
        next_id = (int)CLAMP(json_int(j, "next", 1), 1, 1 << 30);
        for (const Json *x = list ? list->child : NULL; x; x = x->next) {
            int id = (int)CLAMP(json_int(x, "id", 0), 0, 1 << 30);
            if (id <= 0 || !json_str(x, "email") || acc_of(id)) continue;
            next_id = MAX(next_id, id + 1);
            const Json *hosts = json_get(x, "hosts"), *without = json_get(x, "without");
            Acc *up = acc_of((int)json_int(x, "parent", 0));
            bool shared = json_int(x, "parent", 0) != 0;
            if (shared && (!up || !json_str(x, "account"))) continue;
            Cred *cred;
            if (up) cred = jmap_cred_ref(up->cred);
            else {
                char *name = secret_name(json_str(x, "email"), id);
                cred = jmap_cred_new(name, NULL, json_bool(x, "token", false) || json_bool(x, "oauth", false), json_bool(x, "oauth", false) ? &(Grant){0} : NULL);
                free(name);
            }
            Acc *a = acc_new(id, json_str(x, "email"), json_str(x, "name"), json_str(x, "url"), json_str(x, "user"), (u32)json_int(x, "color", 0), cred);
            if (up) acc_under(a, up, json_str(x, "account"));
            for (const Json *k = hosts && hosts->type == J_ARR ? hosts->child : NULL; k; k = k->next) if (k->type == J_STR) jmap_strs_add(&a->hosts, k->str);
            for (const Json *k = without && without->type == J_ARR ? without->child : NULL; k; k = k->next) if (k->type == J_STR) jmap_strs_add(&a->without, k->str);
            acc_host(a);
            acc_start(a);
        }
    }
    arena_free(&arena);
    buf_free(&b);
}

// Accounts that were removed end on threads of their own; the last ones out are waited for
static pthread_mutex_t reap_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t reap_cv = PTHREAD_COND_INITIALIZER;
static int reaping;
void jmap_run_unsaved(Acc *a, Post *p) {
    Account *m = a ? account_get(a->parent ? a->parent : a->id) : NULL;
    if (!m) return;
    set_text(&m->unsaved, p->a);
    model_changed(CH_ACCOUNTS);
}
bool jmap_acc_secret(Acc *a) { // on the worker: asking for it may take a while
    bool unsaved, ok = jmap_cred_load(a->cred, a->no_secret, &unsaved, &a->stop);
    if (!a->parent) {
        Post *p = jmap_post_new(a, jmap_run_unsaved);
        if (unsaved) p->a = arena_strndup(&p->arena, a->no_secret, strlen(a->no_secret));
        jmap_post_send(p);
    }
    return ok;
}
static void *reap(void *user) {
    Acc *a = user;
    char file[40];
    snprintf(file, sizeof file, "mail-%d", a->id);
    Cred *cred = a->parent ? NULL : jmap_cred_ref(a->cred); // that of a shared account is somebody else's to forget
    jmap_acc_quiet(a);
    for (int i = 0; i < a->ops.n; i++) jmap_rec_forget(a, a->ops.v[i]);
    for (int i = 0; i < a->incoming.n; i++) jmap_rec_forget(a, a->incoming.v[i]);
    for (int i = 0; i < a->refused.n; i++) jmap_rec_forget(a, a->refused.v[i]);
    jmap_litter_adopt(a);
    while (a->litter.n) { char *id = xstrdup(a->litter.v[a->litter.n - 1]); jmap_litter_gone(a, id); free(id); }
    while (a->mine.n) { char *id = xstrdup(a->mine.v[a->mine.n - 1]); jmap_sub_forget(a, id); free(id); }
    while (a->refs.n) { char *ref = xstrdup(a->refs.v[a->refs.n - 1].ref); jmap_ref_set(a, ref, NULL); free(ref); }
    char key[40];
    snprintf(key, sizeof key, "op-whose/%d", a->id); jmap_db_del(local, key);
    snprintf(key, sizeof key, "op-were/%d", a->id); jmap_db_del(local, key);
    acc_end(a, true);
    jmap_db_remove(file);
    if (cred) jmap_cred_forget(cred, &quitting);
    jmap_cred_drop(cred);
    pthread_mutex_lock(&reap_mu);
    reaping--;
    pthread_cond_broadcast(&reap_cv);
    pthread_mutex_unlock(&reap_mu);
    return NULL;
}
static void *end_all(void *none) {
    (void)none;
    jmap_web_stop();
    for (int i = 0; i < accs.n; i++) acc_interrupt(accs.v[i]);
    for (int i = 0; i < accs.n; i++) acc_end(accs.v[i], false);
    vec_free(&accs);
    while (fetches.n) fetch_free(fetches.v[0]); // nobody answers these any more
    vec_free(&fetches);
    atomic_store(&quitting, true);
    pthread_mutex_lock(&reap_mu);
    while (reaping) pthread_cond_wait(&reap_cv, &reap_mu);
    pthread_mutex_unlock(&reap_mu);
    jmap_finished_end();
    close_files();
    pthread_mutex_lock(&end_mu);
    ending = false;
    pthread_cond_broadcast(&end_cv);
    pthread_mutex_unlock(&end_mu);
    return NULL;
}
void engine_stop(void) {
    if (!ended(0)) return;
    jmap_flows_end();
    while (granted.n) granted_drop(0);
    vec_free(&granted);
    if (!started) { close_files(); return; }
    for (int i = 0; i < accs.n; i++) {
        pthread_mutex_lock(&accs.v[i]->mu);
        accs.v[i]->leaving = true;
        pthread_cond_signal(&accs.v[i]->wake);
        pthread_mutex_unlock(&accs.v[i]->mu);
    }
    double start = now_s(), end = start + 1;
    for (int i = 0; i < accs.n; i++) {
        Acc *a = accs.v[i];
        for (bool done = false; !done && now_s() < end;) {
            pthread_mutex_lock(&a->mu);
            done = a->worker_done && !jmap_secret_saving(); // a renewal may be under way in the pool, too
            // Cut off now, nobody could say whether it went out; a new password would be lost, and a renewed sign-in for good (486, 487)
            if (a->submitting || jmap_secret_saving() || (!a->parent && !a->worker_done && jmap_cred_fresh(a->cred))) end = MAX(end, MIN(now_s() + 1, start + 8));
            pthread_mutex_unlock(&a->mu);
            if (!done) nap();
        }
    }
    ending = true;
    pthread_t t;
    if (pthread_create(&t, NULL, end_all, NULL)) end_all(NULL); else pthread_detach(t);
    // What was written lies with the kernel, which brings it to the disk when that comes back. So nobody has to stand here
    if (!ended(jmap_end_wait)) log_msg("engine: the disk does not answer, we leave without it");
    for (int i = 0; i < accepted.n; i++) { free(accepted.v[i].email); free(accepted.v[i].host); }
    vec_free(&accepted);
    started = false;
}
static void take_over(Acc *a, Acc *old) { // the same mail with another way in: what is there stays
    acc_interrupt(old);
    a->prev = old;
    memcpy(a->whose_seen, old->whose_seen, sizeof a->whose_seen);
    for (int i = 0; i < old->gens.n; i++) vec_push(&a->gens, old->gens.v[i]);
    vec_push(&a->gens, old->gen);
    a->shadows.v = old->shadows.v; a->shadows.n = old->shadows.n; a->shadows.cap = old->shadows.cap;
    old->shadows.v = NULL; old->shadows.n = old->shadows.cap = 0;
    a->exceptions.v = old->exceptions.v; a->exceptions.n = old->exceptions.n; a->exceptions.cap = old->exceptions.cap;
    old->exceptions.v = NULL; old->exceptions.n = old->exceptions.cap = 0;
}
static Acc *acc_beside(const Acc *up, int id, const char *jid, const char *name, u32 color) { // somebody else's account in the session of `up`
    Acc *a = acc_new(id, name, "", up->url, up->user, color, jmap_cred_ref(up->cred));
    acc_under(a, up, jid);
    for (int i = 0; i < up->hosts.n; i++) jmap_strs_add(&a->hosts, up->hosts.v[i]);
    return a;
}
int engine_add_account(const char *email, const char *name, const char *url, const char *user, const char *secret, bool token) {
    if (engine_is_demo() || !email || !*email) return 0;
    int g = token && !(secret && *secret) ? granted_for(email) : -1;
    started = true;
    local_db();
    Acc *old = NULL;
    for (int i = 0; i < accs.n; i++) if (!accs.v[i]->parent && str_ieq(accs.v[i]->email, email)) { old = accs.v[i]; vec_del(&accs, i); break; }
    int id = old ? old->id : next_id++;
    char *slot = secret_name(email, id);
    Cred *cred = jmap_cred_new(slot, secret ? secret : "", token, g >= 0 ? &granted.v[g].g : NULL);
    free(slot);
    if (g >= 0) granted_drop(g);
    Acc *a = acc_new(id, email, name && *name ? name : old ? old->name : "", url, user && *user ? user : email, old ? old->color : 0, cred);
    accepted_for(email, &a->hosts);
    acc_host(a);
    if (old) {
        for (int i = 0; i < old->without.n; i++) jmap_strs_add(&a->without, old->without.v[i]);
        take_over(a, old);
    }
    acc_start(a);
    // What others share comes in by the same door, so it needs the new key too
    Vec(Acc *) kids = {0};
    for (int i = accs.n; old && i-- > 0;) if (accs.v[i]->parent == id) { vec_push(&kids, accs.v[i]); vec_del(&accs, i); }
    for (int i = kids.n; i-- > 0;) {
        Acc *k = acc_beside(a, kids.v[i]->id, kids.v[i]->jid, kids.v[i]->email, kids.v[i]->color);
        set_text(&k->name, kids.v[i]->name);
        take_over(k, kids.v[i]);
        acc_start(k);
    }
    vec_free(&kids);
    accounts_save();
    model_changed(CH_ACCOUNTS);
    return id;
}
static bool by_server; // it is no longer shared; otherwise the person does not want to see it
void engine_remove_account(int id) {
    Acc *a = acc_of(id);
    if (!a) return;
    for (int i = accs.n; i-- > 0;) { // first what hangs on it
        if (i >= accs.n || accs.v[i]->parent != id) continue;
        bool was = by_server;
        by_server = true;
        account_remove(accs.v[i]->id); // comes back here
        by_server = was;
    }
    Acc *up = a->parent ? acc_of(a->parent) : NULL;
    if (up && !by_server) jmap_strs_add(&up->without, a->jid);
    for (int i = 0; i < accs.n; i++) if (accs.v[i] == a) { vec_del(&accs, i); break; }
    accounts_save();
    char key[40];
    snprintf(key, sizeof key, "vacation-%d", id);
    engine_save_blob(key, NULL);
    snprintf(key, sizeof key, "sieve-%d", id);
    engine_save_blob(key, NULL);
    acc_interrupt(a);
    pthread_mutex_lock(&reap_mu);
    reaping++;
    pthread_mutex_unlock(&reap_mu);
    pthread_t t;
    if (pthread_create(&t, NULL, reap, a)) reap(a);
    else pthread_detach(t);
}
void jmap_run_pushed(Acc *a, Post *p) { // one stream serves the account and all that is shared with it
    for (int i = 0; a && i < accs.n; i++) {
        Acc *c = accs.v[i];
        if (c->parent != a->id || !str_eq(c->jid, p->a)) continue;
        pthread_mutex_lock(&c->mu);
        c->told = true;
        for (int t = 0; t < T_COUNT; t++) if (json_str(p->json, JMAP_TYPES[t].name)) set_text(&c->pushed[t], json_str(p->json, JMAP_TYPES[t].name));
        pthread_cond_signal(&c->wake);
        pthread_mutex_unlock(&c->mu);
    }
}
// What others share with the person, as the session lists it: accounts of their own
// here, which come and go with it
void jmap_run_shared(Acc *a, Post *p) {
    if (!a || a->parent) return;
    bool changed = false;
    for (int i = accs.n; i-- > 0;) {
        if (i >= accs.n || accs.v[i]->parent != a->id) continue;
        bool there = false;
        for (int k = 0; k + 2 < p->n && !there; k += 3) there = str_eq(p->ids[k], accs.v[i]->jid);
        if (there) { accs.v[i]->missed = 0; continue; }
        if (!accs.v[i]->missed++) { // a server may answer badly for once, and with the account goes what waits there: only at the second time
            pthread_mutex_lock(&a->mu);
            a->look_soon = true;
            pthread_cond_signal(&a->wake);
            pthread_mutex_unlock(&a->mu);
            continue;
        }
        if (accs.v[i]->shadows.n) {
            char why[ERR_TEXT];
            snprintf(why, sizeof why, tr("What you did last in what %.150s shares with you was not done: it is no longer shared."), accs.v[i]->name && *accs.v[i]->name ? accs.v[i]->name : accs.v[i]->email);
            model_op_failed(&(Op){.type = OP_KEYWORDS, .account = a->id}, why);
        }
        by_server = true;
        account_remove(accs.v[i]->id);
        by_server = false;
        changed = true;
    }
    for (int k = 0; k + 2 < p->n; k += 3) {
        Acc *c = NULL;
        bool unwanted = false;
        for (int i = 0; i < accs.n; i++) if (accs.v[i]->parent == a->id && str_eq(accs.v[i]->jid, p->ids[k])) c = accs.v[i];
        for (int i = 0; i < a->without.n; i++) unwanted |= str_eq(a->without.v[i], p->ids[k]);
        if (unwanted) continue;
        if (!c) {
            c = acc_beside(a, next_id++, p->ids[k], p->ids[k + 1], 0);
            acc_start(c);
            changed = true;
        }
        Account *m = account_get(c->id);
        if (m) m->readonly = *p->ids[k + 2];
    }
    if (changed) accounts_save();
    model_changed(CH_ACCOUNTS);
}
void engine_save_account(const Account *m) {
    Acc *a = m ? acc_of(m->id) : NULL;
    if (!a) return;
    set_text(&a->name, m->name ? m->name : "");
    a->color = m->color;
    accounts_save();
}
// The address and name that worked, when they turned out to be others
void jmap_run_unshared(Acc *a, Post *p) { // the account through which it came looks at once what it still has, and lets this one go
    (void)p;
    Acc *up = a && a->parent ? acc_of(a->parent) : NULL;
    if (!up) return;
    pthread_mutex_lock(&up->mu);
    up->sync_now = true;
    pthread_cond_signal(&up->wake);
    pthread_mutex_unlock(&up->mu);
}
void jmap_run_found(Acc *a, Post *p) {
    if (!a) return;
    set_text(&a->url, p->a);
    set_text(&a->user, p->b);
    accounts_save();
}
