// The engine as the model calls it, on the interface thread; what comes back
// from the other threads; and the accounts' beginning and end.
#include "mail/draft_json.h"
#include "mail/jmap_ops.h"
#include "mail/parts.h"
#include "crypto/crypto.h"
#include "draw/image.h"
#include "pim/pim.h"
#include "sys/sys.h"
#include <dirent.h>
#include <errno.h>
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
        *s = (Set){.cap = MAX(8, (u32)old.n * 4 > old.cap ? old.cap * 2 : old.cap)};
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
static bool ref_lasts(const char *ref) { // "#17", "#draft17", "#there17"; not "#inbox", which every run finds out itself
    const char *n = ref + (str_starts(ref, "#draft") || str_starts(ref, "#there") ? 6 : 1);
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
    return run == jmap_run_op_done || run == jmap_run_op_failed || run == jmap_run_made || run == jmap_run_sent || run == jmap_run_begun || run == jmap_run_draft_news || run == jmap_run_draft_files || run == jmap_run_bring || run == jmap_run_brought || run == jmap_run_twice;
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
static void bring_awake(const Acc *from);
static bool mail_here(Acc *a, const char *jid);
static bool mail_kept_here(Acc *a, const char *jid);
static void run_state(Acc *a, Post *p) {
    Account *m = a ? account_get(a->id) : NULL;
    if (!m) return;
    if (p->kind == ACC_OK && m->state != ACC_OK) bring_awake(a);
    m->state = (AccState)p->kind;
    if (p->a && m->told) set_text(&a->refusal_said, m->error); // the trouble goes first, and what was refused comes back when it is over
    if (!p->a && !m->told && a->refusal_said) { set_text(&m->error, a->refusal_said); m->told = true; set_text(&a->refusal_said, NULL); }
    if (p->a || !m->told) set_text(&m->error, p->a), m->told = m->news = false; // that it is connected does not take back what was refused a moment ago
    if (!p->a) m->news = m->says.n > 0; // what no window had shown when the trouble came
    model_changed(CH_ACCOUNTS);
}
void jmap_run_unsaid(Acc *a, Post *p) { // what was told is not so any more
    Account *m = a ? account_get(a->id) : NULL;
    if (a && str_eq(a->refusal_said, p->a)) set_text(&a->refusal_said, NULL);
    if (m) account_unsay(m, p->a), m->news &= m->says.n > 0;
    if (!m || !m->told || !str_eq(m->error, p->a)) return;
    set_text(&m->error, NULL), m->told = false;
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
    m->sieve_ids = p->kind & 1 << CAP_COUNT;
    model_changed(CH_ACCOUNTS);
}

// ── Letters on their way from one account into another ───────────
// "1/Mabc" → "2 17": the letter Mabc of account 1 is shown in account 2 as "#17", until the server there has it (OP_BRING) and the old one is deleted. One that is copied stands in both
static Set moving; // interface
static void going_key(int account, const char *jid, char out[600]) { snprintf(out, 600, "%d/%.500s", account, jid); }
static void goes(int account, const char *jid, const Acc *to, int temp) { // to NULL: not any more
    char key[600], where[40];
    going_key(account, jid, key);
    if (!to) { jmap_set_del(&moving, key); return; }
    snprintf(where, sizeof where, "%d %d", to->id, temp);
    jmap_map_put(&moving, key, where);
}
static Acc *goes_once(int account, const char *jid, char ref[16]) { // into which account, and as what
    char key[600];
    int id, temp;
    going_key(account, jid, key);
    const char *where = moving.n ? jmap_map_get(&moving, key) : NULL;
    char *is = moving.n && !where && *jid == '#' && acc_of(account) ? jmap_ref_find(acc_of(account), jid) : NULL; // it has arrived there, and goes on under its own name
    if (is) going_key(account, is, key), where = jmap_map_get(&moving, key), free(is);
    Acc *next = where && sscanf(where, "%d %d", &id, &temp) == 2 ? acc_of(id) : NULL;
    if (next) snprintf(ref, 16, "#%d", temp);
    return next;
}
static Acc *goes_to(int account, const char *jid, char ref[16]) { // where it is shown now, and as what; NULL: here
    Acc *to = NULL;
    for (int far = 0; far < 8; far++) { // it may be on its way on
        Acc *next = goes_once(account, jid, ref);
        if (!next) break;
        to = next, account = next->id, jid = ref;
    }
    return to;
}
static Shadow *bringing(Acc *a, const char *jid) { // the order that brings "#17" here; NULL: none
    for (int i = 0; a && jid && *jid == '#' && i < a->shadows.n; i++) if (a->shadows.v[i].type == OP_BRING && a->shadows.v[i].from && a->shadows.v[i].temp == atoi(jid + 1)) return &a->shadows.v[i];
    return NULL;
}
static Acc *lies_at(int account, const char **jid) { // where the server has it by now
    Acc *a = acc_of(account);
    for (int far = 0; far < 8; far++) {
        const Shadow *s = bringing(a, *jid);
        Acc *from = s ? acc_of(s->from) : NULL;
        if (!from) break;
        a = from, *jid = s->from_jid;
    }
    return a;
}
static void goes_as(const Acc *a, const char *ref, const char *jid) { // "#17" has its id: whoever takes it further on says that one
    for (int i = 0; i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) {
            Shadow *s = &accs.v[i]->shadows.v[k];
            if (s->type != OP_BRING || s->from != a->id || !str_eq(s->from_jid, ref)) continue;
            if (!s->copy) goes(a->id, ref, NULL, 0), goes(a->id, jid, accs.v[i], s->temp);
            free(s->from_jid);
            s->from_jid = xstrdup(jid);
            jmap_leaving_named(accs.v[i]->id, s->key, jid);
        }
}
static void go_by_name(void) { // what an earlier run has ordered may say "#17" for a letter that has its id by now
    for (int i = 0; i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) {
            const Shadow *s = &accs.v[i]->shadows.v[k];
            Acc *from = s->type == OP_BRING && s->from && *s->from_jid == '#' ? acc_of(s->from) : NULL;
            char *ref = from ? xstrdup(s->from_jid) : NULL, *is = from ? jmap_ref_find(from, ref) : NULL;
            if (is) goes_as(from, ref, is);
            free(ref); free(is);
        }
}
static void bring_off(Shadow *s) { // that letter does not come any more, or it is here: it is shown where it lies
    if (s->type != OP_BRING || !s->from) return;
    if (!s->copy) goes(s->from, s->from_jid, NULL, 0);
    s->from = 0;
}
static void bring_awake(const Acc *from) { // the line there is back, or something has been done to a letter there: whoever waits for one asks again
    for (int i = 0; i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++)
            if (accs.v[i]->shadows.v[k].type == OP_BRING && accs.v[i]->shadows.v[k].from == from->id) jmap_bring_say(accs.v[i]->gen, accs.v[i]->shadows.v[k].uid, BRING_LIVE, NULL);
}
bool engine_comes(int account, const char *jid) { return bringing(acc_of(account), jid) != NULL; }
static int bursts, burst_all; // letters on their way, and how many there were since it was none
int engine_bringing(int *to, int *all, bool *slow) {
    int n = 0, into = -1;
    *slow = false;
    for (int i = 0; i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) if (accs.v[i]->shadows.v[k].type == OP_BRING) n++, *slow |= atomic_load(&accs.v[i]->bring_slow), into = into < 0 || into == accs.v[i]->id ? accs.v[i]->id : 0;
    if (!n) burst_all = 0; else burst_all += MAX(n - bursts, 0);
    bursts = n;
    *to = MAX(into, 0), *all = MAX(burst_all, n);
    return n;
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
// The numbers beside the mailboxes are the server's, and it does not know yet what waits here: after a start without a network they
// would contradict the list for as long as that lasts
static bool waits_for(const Acc *a, const Mail *m) {
    for (int i = 0; i < a->shadows.n; i++) if (jmap_set_has(&a->shadows.v[i].ids, m->jid)) return true;
    return false;
}
static void tally(const Acc *a, const Mail *m, int by) {
    bool unread = true;
    for (int i = 0; i < m->n_kw; i++) if (str_ieq(m->kw[i], "$seen") || str_ieq(m->kw[i], "$draft")) unread = false;
    for (int i = 0; i < m->n_boxes; i++) {
        Mailbox *b = box_get(model_box_id(a->id, m->boxes[i]));
        if (!b) continue;
        b->total = MAX(b->total + by, 0);
        if (unread) b->unread = MAX(b->unread + by, 0);
    }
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
// The server speaks of a letter that is on its way here from another account: it has got there, and the answer was lost or is still to come. It is shown already, as "#17"
static bool arriving(Acc *a, const Mail *m) {
    if (model_find(a->id, m->jid)) return false;
    for (int i = 0; i < a->shadows.n; i++) if (a->shadows.v[i].type == OP_DESTROY && jmap_set_has(&a->shadows.v[i].ids, m->jid)) return false; // one that looks like it, and is about to go
    for (int i = 0; i < a->shadows.n; i++) {
        Shadow *s = &a->shadows.v[i];
        if (s->type != OP_BRING || !(s->from || s->off) || (s->hid && !str_eq(s->hid, m->jid)) || (u64)s->size != m->e.size || !str_eq(s->subject, m->e.subject ? m->e.subject : "") || !(s->mid && m->e.message_id ? str_eq(s->mid, m->e.message_id) : s->date == m->e.date)) continue;
        char ref[16], *box = s->add.n ? jmap_ref_find(a, s->add.v[0]) : NULL;
        snprintf(ref, sizeof ref, "#%d", s->temp);
        bool in = false;
        for (int k = 0; k < m->n_boxes; k++) in |= str_eq(m->boxes[k], box);
        free(box);
        char *is = jmap_ref_find(a, ref);
        Acc *from = acc_of(s->from);
        const bool stands = s->off || model_find(a->id, ref) || goes_to(a->id, ref, (char[16]){0}) || (!s->copy && !is && from && mail_here(from, s->from_jid)); // or it will in a moment, when that account has told of it (jmap_run_mails). A copy that an earlier run has ordered does not. Or it has gone on from here already
        free(is);
        if (!in || !stands) continue;
        set_text(&s->hid, m->jid);
        return true;
    }
    return false;
}
static void move_str(char **to, char **from) { free(*to); *to = *from; *from = NULL; }
static void move_addrs(Addrs *to, Addrs *from) { addrs_free(to); *to = *from; *from = (Addrs){0}; }
void jmap_run_mails(Acc *a, Post *p) {
    if (!a) return;
    if (p->flag) go_by_name();
    struct { const char *jid; int id; } memo[8] = {0}; // most letters lie in the same few mailboxes
    int slot = 0;
    for (int i = 0; i < p->mails.n; i++) {
        Mail *m = &p->mails.v[i];
        char ref[16];
        Acc *there = goes_to(a->id, m->jid, ref), *in = a;
        const Shadow *goes_so = there ? bringing(there, ref) : NULL;
        if (m->full && !goes_so && arriving(a, m)) continue;
        const bool other = p->flag && (goes_so || waits_for(a, m)); // read from the disk
        if (other) tally(a, m, -1);
        if (!waiting_ops(a, &p->arena, m)) continue;
        if (goes_so) { // into another account: it is shown there, and if that was ordered by an earlier run it is not yet
            if (!m->full || model_find(there->id, ref)) continue;
            char *is = jmap_ref_find(there, ref);
            const char *const was = m->jid;
            // It has arrived, and the run ended before the old one was to go: it stands there by its own name, or has gone on from there
            char **boxes = m->boxes;
            const int n_boxes = m->n_boxes;
            m->boxes = goes_so->add.v, m->n_boxes = goes_so->add.n;
            bool stays = !is || !(model_find(there->id, is) || mail_kept_here(there, is));
            if (is && stays) m->jid = is, stays = !goes_to(there->id, is, (char[16]){0}) && waiting_ops(there, &p->arena, m);
            m->jid = arena_strndup(&p->arena, was, strlen(was)), m->boxes = boxes, m->n_boxes = n_boxes;
            free(is);
            if (!stays) continue;
            in = there;
            m->thread = arena_printf(&p->arena, "%d/%s", a->id, m->thread);
            m->is_new = false;
            Acc *at = a, *next;
            for (char name[16]; stays && !str_eq(m->jid, ref) && (next = goes_once(at->id, m->jid, name)); at = next) { // by way of others, perhaps: what was done to it there goes with it
                const Shadow *step = bringing(next, name);
                if (!step) break;
                m->jid = arena_strndup(&p->arena, name, strlen(name));
                m->boxes = step->add.v, m->n_boxes = step->add.n;
                overlay(&m->kw, &m->n_kw, &p->arena, &(Strs){0}, &step->remove);
                stays = waiting_ops(next, &p->arena, m);
                char *own = jmap_ref_find(next, name), *as = m->jid; // orders that call it by its own name already
                if (own && stays) m->jid = own, stays = waiting_ops(next, &p->arena, m), m->jid = as;
                free(own);
            }
            if (!stays || !str_eq(m->jid, ref)) continue;
            char *made = jmap_ref_find(there, ref); // it has just been told by which name it is known there, and nothing would give it that any more
            if (made) m->jid = arena_strndup(&p->arena, made, strlen(made));
            free(made);
            for (int k = 0; k < m->n_boxes; k++) model_box(there->id, m->boxes[k]); // those of that account may come later
            memset(memo, 0, sizeof memo);
        }
        if (other) tally(in, m, 1);
        Email *e = m->full ? model_email(in->id, m->jid, m->thread) : model_find(a->id, m->jid);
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
            if (!id && (id = model_box_id(in->id, m->boxes[k]))) { memo[slot].jid = m->boxes[k]; memo[slot].id = id; slot = (slot + 1) % COUNT(memo); }
            if (id) vec_push(&e->boxes, id);
        }
        e->snooze_until = 0;
        for (int k = 0; k < m->n_kw; k++) e->snooze_until = MAX(e->snooze_until, kw_snooze_time(m->kw[k]));
        e->send_at = m->send_at;
        model_keywords(e, (const char *const *)m->kw, m->n_kw);
        model_email_ready(e, m->is_new);
        if (goes_so) memset(memo, 0, sizeof memo);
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
static const Json *answered_event(Acc *a, Arena *arena, const Json *event, const Json *say, const char *day) { // our own line among the guests, of all days or of one
    char *patch = answer_patch_json(event, day, say, mine, a);
    if (!patch) return event;
    event = jmap_json_patched(arena, event, json_parse(arena, patch, strlen(patch)));
    free(patch);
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
// Which of the orders on their way are about something in this list: with an address book on its way there are 20,000, and each page that comes would ask all of them for each of its cards
static int *orders_for(const Acc *a, Arena *arena, const char *kind, const Json *list, int *n) {
    int *out = arena_alloc(arena, (size_t)(a->shadows.n + 1) * sizeof *out);
    Set here = {0};
    for (const Json *o = list->child; o; o = o->next) if (json_str(o, "id")) jmap_set_add(&here, json_str(o, "id"));
    *n = 0;
    for (int i = 0; i < a->shadows.n; i++) {
        const Set *ids = &a->shadows.v[i].ids;
        if (!concerns(&a->shadows.v[i], kind)) continue;
        bool any = false;
        for (u32 k = 0; k < ids->cap && !any; k++) { const char *id = ids->v[k] ? jmap_set_at(ids, k) : NULL; any = id && jmap_set_has(&here, id); }
        if (any) out[(*n)++] = i;
    }
    jmap_set_free(&here);
    return out;
}
static const Json *under_ops(Acc *a, Arena *arena, int type, const Json *list) {
    const char *kind = kind_of(type);
    const bool moves = anything_moves();
    bool any = moves;
    for (int i = 0; i < a->shadows.n && !any; i++) any = concerns(&a->shadows.v[i], kind);
    if (!any || !list || list->type != J_ARR) return list;
    int n = 0;
    const int *of = orders_for(a, arena, kind, list, &n);
    Json *out = arena_alloc(arena, sizeof *out), **tail = &out->child;
    out->type = J_ARR;
    for (const Json *o = list->child; o; o = o->next) {
        const char *id = json_str(o, "id");
        const Json *now = moves && moving_away(a, kind, id) ? NULL : o;
        for (int i = 0; i < n && now; i++) {
            const Shadow *s = &a->shadows.v[of[i]];
            if (!id || !jmap_set_has(&s->ids, id)) continue;
            if ((s->type == OP_DEL && !s->json) || s->type == OP_BOX_DEL) { now = NULL; break; }
            const Json *change = s->json ? json_parse(arena, s->json, strlen(s->json)) : NULL;
            if (!change || change->type != J_OBJ) continue;
            now = s->type == OP_ANSWER ? answered_event(a, arena, now, change, s->name) : jmap_json_patched(arena, now, change);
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
    Vec(int) called = {0};
    #define DELETED(jid) (model_box_id(a->id, jid) && !box_get(model_box_id(a->id, jid))) // here, a moment ago: that may still be taken back, and the server has not heard of it
    for (const Json *j = list->child; j; j = j->next) if (json_str(j, "id") && !DELETED(json_str(j, "id"))) model_box(a->id, json_str(j, "id"));
    for (const Json *j = list->child; j; j = j->next) {
        const char *id = json_str(j, "id"), *up = json_str(j, "parentId");
        Mailbox *held = id ? act_box_held(a->id, id) : NULL;
        if (held) { // another name or place that it has got meanwhile: Undo brings it back with that, and not with the old one (1030)
            const Role role = held->role; // perhaps by its name, see below
            jmap_box_from_json(j, held);
            if (held->role == ROLE_NONE) held->role = role;
            if (!up || !DELETED(up)) held->parent = up ? model_box_id(a->id, up) : 0;
        }
        if (!id || DELETED(id)) continue;
        Mailbox *b = model_box(a->id, id);
        char *was = xstrdup(b->name);
        const int under = b->parent;
        jmap_box_from_json(j, b);
        if (a->parent) b->shared = false; // that is theirs to say
        if (a->parent) b->subscribed = true; // a server may leave it to us to subscribe to what others share; the person sees it anyway
        if (!up || !DELETED(up)) b->parent = up ? model_box_id(a->id, up) : 0; // else it has moved up here
        if (*was && (!str_eq(was, b->name) || under != b->parent)) vec_push(&called, b->id); // without a name we did not know it yet
        free(was);
        for (int i = 0; i < COUNT(NAMED) && !up && b->role == ROLE_NONE; i++)
            if (str_eq(b->name, NAMED[i].name)) {
                Mailbox *other = box_role(a->id, NAMED[i].role);
                if (!other || other == b || (other->jid && *other->jid == '#')) b->role = NAMED[i].role;
            }
    }
    #undef DELETED
    for (int i = 0; i < called.n; i++) model_box_called(called.v[i]);
    vec_free(&called);
    model_changed(CH_BOXES);
}
// Some servers name a whole domain, "*@x.ge": whoever has it may write as any address there (RFC 8621, 6). It is nobody's address itself
bool jmap_for_domain(const char *identity, const char *address) {
    const char *at = address ? strrchr(address, '@') : NULL;
    return at && at > address && str_starts(identity, "*@") && str_ieq(identity + 1, at);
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
        if (str_starts(d.email, "*@")) { // shown as the account's own address, if that has no identity of its own
            bool known = !jmap_for_domain(d.email, m->email);
            for (const Json *x = list->child; x && !known; x = x->next) known = str_ieq(json_str(x, "email"), m->email);
            for (int i = 0; i < m->identities.n && !known; i++) known = str_ieq(m->identities.v[i].email, m->email);
            if (known) { free(d.id); free(d.name); free(d.email); free(d.signature_html); addrs_free(&d.reply_to); addrs_free(&d.bcc); continue; }
            free(d.email), d.email = xstrdup(m->email);
        }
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
static void take_members(Acc *a, const Set *here, const char *id, const Json *members) {
    Contact *c = model_contact(a->id, id);
    Vec(int) fresh = {0}; // made here, and the server has not told of them yet: they stay in
    for (int i = 0; c->members.n && i < contact_count(); i++) for (int k = 0; *contact_at(i)->jid == '#' && k < c->members.n; k++) if (c->members.v[k] == contact_at(i)->id) vec_push(&fresh, c->members.v[k]);
    bool lacks = false;
    c->members.n = 0;
    for (const Json *x = members && members->type == J_OBJ ? members->child : NULL; x; x = x->next) {
        const char *of = jmap_map_get(&a->uid_of, x->key), *bare = str_istarts(x->key, "urn:uuid:") ? x->key + 9 : NULL;
        char whole[600];
        if (!of && !bare) snprintf(whole, sizeof whole, "urn:uuid:%.580s", x->key); // a vCard names its members as addresses, and itself often without: see contact_patch_json (962)
        if (!of) of = jmap_map_get(&a->uid_of, bare ? bare : whole);
        const char *number = jmap_map_get(here, of);
        if (number) vec_push(&c->members, atoi(number)); else lacks = true; // a group may go on listing one that was deleted
    }
    for (int i = 0; i < fresh.n; i++) vec_push(&c->members, fresh.v[i]);
    vec_free(&fresh);
    int at = 0;
    while (at < a->lacking.n && !str_eq(a->lacking.v[at], id)) at++;
    if (lacks && at == a->lacking.n) jmap_strs_add(&a->lacking, id);
    else if (!lacks && at < a->lacking.n) free(a->lacking.v[at]), vec_del(&a->lacking, at);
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
        const Json *in = json_get(j, "addressBookIds");
        in = in && in->type == J_OBJ ? in->child : NULL;
        if (in) c->book = *in->key == '#' ? 0 : model_book(a->id, in->key)->id;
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
    groups |= a->lacking.n > 0;
    Set here = {0}; // id → the number the model has given it
    for (int i = 0; groups && i < contact_count(); i++) {
        char number[12];
        snprintf(number, sizeof number, "%d", contact_at(i)->id);
        if (contact_at(i)->account == a->id) jmap_map_put(&here, contact_at(i)->jid, number);
    }
    for (const Json *j = groups ? p->json->child : NULL; j; j = j->next) { // the members may have come after their group
        const Json *members = json_get(j, "members");
        if (json_str(j, "id") && members && members->type == J_OBJ) take_members(a, &here, json_str(j, "id"), members);
    }
    // The people may come after their group too, page by page: it would lack them, and a letter to the group would not go to them, until the next start (867)
    for (int i = a->lacking.n; i-- > 0;) {
        char *id = xstrdup(a->lacking.v[i]), *text = jmap_map_get(&here, id) ? engine_object(a->id, "ContactCard", id) : NULL;
        Arena arena = {0};
        if (text) take_members(a, &here, id, json_get(json_parse(&arena, text, strlen(text)), "members"));
        else free(a->lacking.v[i]), vec_del(&a->lacking, i);
        arena_free(&arena);
        free(text); free(id);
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
    case T_BOOK:
        for (const Json *j = p->json->child; j; j = j->next) if (json_str(j, "id")) jmap_book_from_json(j, model_book(a->id, json_str(j, "id")));
        model_changed(CH_CONTACTS);
        break;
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
    if (d->from) who = draft_sender(d);
    const char *name = who ? who->name : d->from ? NULL : m->name;
    addrs_free(&e->from);
    vec_push(&e->from, ((Addr){name ? xstrdup(name) : NULL, xstrdup(who ? who->email : d->from ? d->from : m->email)}));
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
    Buf heads = {0}, wishes = {0}; // as they will stand in the server's own, see draft_from_email
    draft_wishes(d, &wishes);
    if (wishes.n) buf_fmt(&heads, "X-Fosta-Draft: %s\n", wishes.p);
    if (d->priority) buf_fmt(&heads, "X-Priority: %d\n", d->priority > 0 ? 1 : 5);
    if (d->ask_receipt) buf_fmt(&heads, "Disposition-Notification-To: %s\n", m->email);
    buf_free(&wishes);
    free(e->headers);
    e->headers = heads.p;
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
        case T_BOOK: model_book_gone(a->id, id); break;
        default: break;
        }
    }
    if (a) model_changed(p->kind == T_BOX ? CH_BOXES : p->kind == T_EMAIL ? CH_EMAILS : p->kind == T_CONTACT || p->kind == T_BOOK ? CH_CONTACTS : CH_CALENDAR);
}

// ── What became of an op ────────────────────────────────────────
static void shadow_free(Shadow *s) {
    jmap_set_free(&s->ids);
    jmap_strs_free(&s->add); jmap_strs_free(&s->remove);
    free(s->kind);
    free(s->json);
    free(s->mark); free(s->name);
    free(s->from_jid);
    free(s->mid); free(s->subject); free(s->hid);
}
static void shown_again(Acc *a, Shadow *s) {
    if (!s->hid) return;
    Buf b = {0};
    buf_fmt(&b, "M%s", s->hid);
    pthread_mutex_lock(&a->mu);
    vec_push(&a->again, b.p);
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}
void jmap_run_op_done(Acc *a, Post *p) {
    bool letters = false;
    for (int i = 0; a && i < a->shadows.n; i++)
        if (a->shadows.v[i].uid == p->uid) { letters = a->shadows.v[i].type <= OP_DESTROY || a->shadows.v[i].type == OP_BRING; shown_again(a, &a->shadows.v[i]); bring_off(&a->shadows.v[i]); shadow_free(&a->shadows.v[i]); vec_del(&a->shadows, i); break; }
    if (letters) bring_awake(a);
    if (a) model_changed(CH_OUTBOX);
}
static bool mail_here(Acc *a, const char *jid) { // as far as we know: true also while nothing has been read yet
    char key[600];
    snprintf(key, sizeof key, "M%.590s", jid);
    pthread_mutex_lock(&a->mu); // the worker may just be changing to another file
    const bool yes = !a->store || jmap_db_has(a->store, key);
    pthread_mutex_unlock(&a->mu);
    return yes;
}
static bool mail_kept_here(Acc *a, const char *jid) { // and not while nothing has been read: then it is told of later (arriving)
    pthread_mutex_lock(&a->mu);
    const bool read = a->store != NULL;
    pthread_mutex_unlock(&a->mu);
    return read && mail_here(a, jid);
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
    Acc *old = o->from ? acc_of(o->from) : NULL;
    char *is = old && o->type == OP_BRING ? jmap_ref_find(old, o->from_jid) : NULL; // it was only on its way there itself
    if (is) free(r->op->from_jid), r->op->from_jid = is;
    if (is && !mail_here(old, is)) set_text(&r->op->from_jid, "#"); // and by now it is nowhere
    // Opening a letter marks it as read, and nobody has asked for that: where it may not be, it is taken back quietly (442)
    bool seen = a->parent && o->type == OP_KEYWORDS && o->quiet;
    if (!seen) model_op_failed(o, p->a);
    if (old) {
        Buf b = {0};
        buf_fmt(&b, "%c%s", o->type == OP_BRING ? 'M' : str_eq(o->kind, "ContactCard") ? 'K' : 'V', o->from_jid);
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
bool engine_back_has(const char *letter, int rev, int file) { char key[80]; kept_back_name(letter, rev, file, key); return jmap_kept_has(key); }
bool engine_back_put(const char *blob, const void *p, size_t n) { return jmap_kept_put(blob + strlen(KEPT_BLOB), p, n); }
// Which sealed copies there are of a letter's files, whatever version they were made for: "since rev/file rev/file ...", written down before they are made. Each file knows
// by OutFile.kept which one has its bytes, and so an older one stays until a newer one is certain (573, 580). What an end in the wrong moment leaves goes when nobody
// has asked for the letter for 60 days (notes_over)
typedef struct { int rev, file; } Copy;
typedef Vec(Copy) Copies;
static void copies_add(Copies *all, Copy c) {
    for (int i = 0; i < all->n; i++) if (all->v[i].rev == c.rev && all->v[i].file == c.file) return;
    vec_push(all, c);
}
static void copies_read(const char *s, Copies *all) {
    Copy c;
    int n;
    for (s = s ? strchr(s, ' ') : NULL; s && sscanf(s, "%d/%d%n", &c.rev, &c.file, &n) == 2; s += n) copies_add(all, c);
}
static void copies_of(const char *letter, char key[40], Copies *all) {
    snprintf(key, 40, "op-back/%.16s", letter);
    char *s = *letter ? engine_load_blob(key) : NULL;
    copies_read(s, all);
    free(s);
}
static void copy_gone(const char *letter, Copy c) { char key[80]; kept_back_name(letter, c.rev, c.file, key), jmap_finished_drop(key), jmap_kept_del(key); }
void engine_back_gone(const char *letter, int rev, int files) { // the list stays: a worker may be writing one just now
    char key[40];
    Copies all = {0};
    copies_of(letter, key, &all);
    for (int i = 0; i < files; i++) copies_add(&all, (Copy){rev, i});
    for (int i = 0; i < all.n; i++) copy_gone(letter, all.v[i]);
    vec_free(&all);
}
void engine_back_list(const Draft *d, bool sent) {
    char key[40], ours[40];
    Copies all = {0}, stay = {0};
    copies_of(d->letter, key, &all);
    const int had = all.n, len = snprintf(ours, sizeof ours, KEPT_BLOB KEPT_BACK "%.16s/", d->letter);
    for (int i = 0; i < d->files.n; i++) {
        const char *names[] = {d->files.v[i].kept, d->files.v[i].blob};
        Copy c;
        for (int k = 0; k < 2; k++) if (names[k] && !strncmp(names[k], ours, (size_t)len) && sscanf(names[k] + len, "%d/%d", &c.rev, &c.file) == 2) copies_add(&stay, c);
    }
    // An earlier one goes only when nothing waits for the disk, and never one of the version before: what lies there may still be of that time
    const bool certain = sent && had && mail_kept();
    const int named = stay.n;
    int last = 0;
    for (int i = 0; i < had; i++) last = MAX(last, all.v[i].rev);
    for (int i = 0; i < had; i++) {
        bool stays = !certain || all.v[i].rev == last;
        for (int k = 0; k < named; k++) stays |= stay.v[k].rev == all.v[i].rev && stay.v[k].file == all.v[i].file;
        if (stays) copies_add(&stay, all.v[i]); else copy_gone(d->letter, all.v[i]);
    }
    for (int i = 0; sent && i < d->files.n; i++) copies_add(&stay, (Copy){d->rev, i});
    Buf b = {0};
    buf_fmt(&b, "%lld", (long long)time(NULL));
    for (int i = 0; i < stay.n; i++) buf_fmt(&b, " %d/%d", stay.v[i].rev, stay.v[i].file);
    if (*d->letter && (had || stay.n)) engine_save_blob(key, b.p);
    buf_free(&b);
    vec_free(&all), vec_free(&stay);
}
static void find_copies(const char *key, const char *v, size_t n, void *user) {
    char *s = xstrndup(v, n), name[80];
    Copies all = {0};
    copies_read(s, &all);
    for (int i = 0; i < all.n; i++) kept_back_name(strrchr(key, '/') + 1, all.v[i].rev, all.v[i].file, name), jmap_strs_add(user, name);
    vec_free(&all);
    free(s);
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
    const bool letter = str_starts(p->a, "Letter");
    for (int i = 0; (letter || str_eq(p->a, "Email")) && i < a->shadows.n; i++) // the server speaks of it by this name from now on
        if (jmap_set_has(&a->shadows.v[i].ids, ref)) jmap_set_add(&a->shadows.v[i].ids, p->b);
    if (letter) goes_as(a, ref, p->b);
    if (*p->a) model_put_made(p->a, p->num, p->b);
    else model_box_made(p->num, p->b);
}
void jmap_run_search(Acc *a, Post *p) { if (a) model_search_result(p->num, a->id, (const char *const *)p->ids, p->n, (SearchEnd)p->kind); }
void jmap_run_local(Acc *a, Post *p) {
    if (!a) return;
    engine_save_blob(p->a, p->b);
    model_changed(CH_SETTINGS);
}
static void body_here(Email *e, const Json *j) {
    if (j) jmap_body_from_json(j, e);
    model_body(e, j ? BODY_READY : BODY_FAILED);
}
void jmap_run_body(Acc *a, Post *p) {
    Email *e = a ? model_find(a->id, p->ids[0]) : NULL;
    if (a && !e) { // it is on its way into another account, and is read there
        char ref[16];
        Acc *to = goes_to(a->id, p->ids[0], ref);
        e = to ? model_find(to->id, ref) : NULL;
    }
    if (p->json && a) jmap_begins_add(a->id, p->buf.p, p->buf.n);
    if (e) body_here(e, p->json);
    for (int i = 0; a && i < accs.n; i++) // and copies of it that are on their way
        for (int k = 0; k < accs.v[i]->shadows.n; k++) {
            const Shadow *s = &accs.v[i]->shadows.v[k];
            if (s->type != OP_BRING || !s->copy || s->from != a->id || !str_eq(s->from_jid, p->ids[0])) continue;
            char ref[16];
            snprintf(ref, sizeof ref, "#%d", s->temp);
            Email *copy = model_find(accs.v[i]->id, ref);
            if (copy && copy->body != BODY_READY) body_here(copy, p->json);
        }
    if (e) model_changed(CH_BODY);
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
    const Email *begun = model_draft_was(d);
    const Email *was = d->draft_email ? email_known(d->draft_email) : NULL; // out of sight already, when it is sent: its draft has to go all the same, also one that another computer wrote (1033)
    u8 rnd[16];
    Buf b = {0};
    random_bytes(rnd, sizeof rnd);
    for (int i = 0; i < 16; i++) buf_fmt(&b, "%02x", rnd[i]);
    const Account *m = account_get(r->op->account);
    const Identity *who = draft_sender(d); // as another address of theirs somebody may not want to show the first one: its domain stands in no Message-ID (661)
    const char *mail = who ? who->email : d->from ? d->from : m ? m->email : NULL, *at = strrchr(mail ? mail : "", '@');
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
    } else if (begun) { // a letter begun earlier: it still answers the same one, also when that is not here any more, and when it is sent (1000)
        if (begun->in_reply_to) r->in_reply_to = xstrdup(begun->in_reply_to);
        if (begun->references) r->references = xstrdup(begun->references);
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
    s.copy = o->copy;
    s.off = o->type == OP_BRING && o->back;
    if (s.off) s.from = 0;
    if (o->type == OP_BRING && !o->copy && !s.off) goes(o->from, o->from_jid, a, o->temp);
    if (o->type == OP_BRING) {
        Arena arena = {0};
        const Json *how = json_parse(&arena, o->json, strlen(o->json)), *off = json_get(how, "off");
        s.size = json_int(how, "size", 0), s.date = json_int(how, "date", 0), s.mid = json_str(how, "mid") ? xstrdup(json_str(how, "mid")) : NULL, s.subject = xstrdup(json_str(how, "subject") ? json_str(how, "subject") : "");
        for (const Json *x = off && off->type == J_ARR ? off->child : NULL; x; x = x->next) if (x->type == J_STR) jmap_strs_add(&s.remove, x->str);
        arena_free(&arena);
        jmap_leaving_add(a, r);
    }
    for (int i = 0; o->type == OP_DESTROY && o->back && i < a->shadows.n; i++) if (a->shadows.v[i].type == OP_BRING && a->shadows.v[i].temp == o->temp) bring_off(&a->shadows.v[i]), a->shadows.v[i].off = true;
    for (int i = 0; o->type == OP_DESTROY && !o->back && i < o->n; i++) { Shadow *was = bringing(a, o->jids[i]); if (was && was->copy) bring_off(was), was->off = true; } // nor a copy that is taken back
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
        if (o->type == OP_ANSWER) free(s.name), s.name = xstrdup(slash + 1);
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
    if (!a->parent) free(r->by), r->by = xstrdup(a->email);
}
static Rec *rec_of(Op *o, Acc **of) { // NULL: it is over already
    Acc *a = *of = o ? acc_of(o->account) : NULL;
    if (!o) return NULL;
    if (!a) { model_op_failed(o, tr("This account is no longer here.")); op_free(o); return NULL; }
    if (o->foreign || o->whose != o->n + (o->type == OP_BOXES || o->type == OP_DESTROY || o->type == OP_BRING ? o->n_add + o->n_remove : 0)) { // see op_id: a mistake of ours, and not one to carry out
        log_msg("engine: refused an op of type %d with ids of another account", (int)o->type);
        model_op_failed(o, tr("This was not done: it would have changed something in another account."));
        op_free(o);
        return NULL;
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
    return r;
}
static void rec_note(Acc *a, const Rec *r, bool last) { // at once: whatever happens now, it is not lost. last: of those that are noted together
    char now[24];
    snprintf(now, sizeof now, "%llu", (unsigned long long)r->key);
    if (last) jmap_db_put(local, "op-last", now, strlen(now));
    jmap_rec_save(a, r);
}
static void rec_queue(Acc *a, Rec *r) {
    if (r->op->type == OP_SEND || r->op->type == OP_FILED) jmap_finished_keep(a, r);
    pthread_mutex_lock(&a->mu);
    vec_push(&a->incoming, r);
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}
void engine_push(Op *o) { engine_push_with(o, NULL, NULL); }
void engine_push_with(Op *o, const char *blob, const char *json) {
    Acc *a;
    Rec *r = rec_of(o, &a);
    if (!r) return;
    jmap_db_together(local, true); // no other lock is taken before its end
    if (blob) jmap_db_put(local, blob, json, strlen(json));
    rec_note(a, r, true);
    jmap_db_together(local, false);
    rec_queue(a, r);
}
void engine_push_all(Op *const *ops, int n) {
    typedef struct { Acc *a; Rec *r; } One;
    Vec(One) all = {0};
    // Of a merge (batch_people) those behind the first one know which one that is, in the queue of another account too. Of one that is taken back the last knows all those before it
    Vec(One) firsts = {0};
    #define MERGED(o) ((o)->group && str_eq((o)->kind, "ContactCard"))
    const bool merge = n > 1 && MERGED(ops[0]) && ops[0]->n;
    for (int i = 0; i < n; i++) {
        One x = {0};
        const bool its = MERGED(ops[i]), first = merge ? !i : its && ops[i]->type == OP_PUT && !ops[i]->n; // asked now: rec_of may free it
        if ((x.r = rec_of(ops[i], &x.a))) vec_push(&all, x);
        for (int k = 0; its && !first && x.r && k < firsts.n; k++) jmap_rec_behind(x.r, firsts.v[k].a, firsts.v[k].r);
        if (first) vec_push(&firsts, x);
    }
    #undef MERGED
    vec_free(&firsts);
    jmap_db_together(local, true);
    for (int i = 0; i < all.n; i++) rec_note(all.v[i].a, all.v[i].r, i == all.n - 1);
    jmap_db_together(local, false);
    for (int i = 0; i < all.n; i++) rec_queue(all.v[i].a, all.v[i].r);
    vec_free(&all);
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
        if (all.v[i].brought) jmap_leaving_handed(a->id, all.v[i].brought), jmap_leaving_end(a->id, all.v[i].brought);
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
static bool same_session(const Acc *a, int other) { // is that one reached by the same sign-in at the same server?
    const Acc *b = acc_of(other);
    return b && (a->parent ? a->parent : a->id) == (b->parent ? b->parent : b->id);
}
void jmap_run_twice(Acc *a, Post *p) { if (a) model_letters_twice(a->id, 1, p->a); }
// ── A letter from one account to another ────────────────────────
// Its order lies with the new account. Only the old one can read it, and what was done to it there comes first
void jmap_run_bring(Acc *a, Post *p) {
    if (!a) return;
    Acc *old = acc_of(p->num);
    if (!old) { jmap_bring_say(a->gen, p->uid, BRING_GONE, tr("This account is no longer here.")); return; }
    char *is = jmap_ref_find(old, p->a);
    bool busy = false, other;
    for (int i = 0; i < old->shadows.n && !busy; i++) {
        const Shadow *s = &old->shadows.v[i];
        busy = jmap_set_has(&s->ids, p->a) || (is && jmap_set_has(&s->ids, is)) || (!is && *p->a == '#' && s->temp == atoi(p->a + 1)); // the last: it is only made there
    }
    pthread_mutex_lock(&old->mu);
    other = *old->whose_seen && *p->b && !str_eq(p->b, "-") && !str_eq(p->b, old->whose_seen) && !str_eq(p->b, old->whose_also); // the same few characters name another letter there
    pthread_mutex_unlock(&old->mu);
    Session *s = jmap_acc_session(old);
    if (other) jmap_bring_say(a->gen, p->uid, BRING_NOT, tr("This address is with another mail server now, or another mailbox there."));
    else if (!is && !busy) jmap_bring_say(a->gen, p->uid, BRING_GONE, tr("This letter is no longer on the server."));
    else if (busy || !s || !s->account[CAP_MAIL]) jmap_bring_say(a->gen, p->uid, BRING_WAIT, NULL);
    else if (p->flag || !same_session(a, p->num)) jmap_job_bring(old, a->gen, p->uid, is, p->ids[0]);
    else {
        Arrived x = {.uid = p->uid, .how = BRING_GO, .jid = xstrdup(is), .account = xstrdup(s->account[CAP_MAIL])};
        pthread_mutex_lock(&a->mu);
        vec_push(&a->arrived, x);
        pthread_cond_signal(&a->wake);
        pthread_mutex_unlock(&a->mu);
    }
    jmap_session_drop(s);
    free(is);
}
void jmap_run_brought(Acc *a, Post *p) {
    if (!a) return;
    Arrived x = {.uid = p->uid, .how = p->kind, .err = p->a ? xstrdup(p->a) : NULL, .jid = p->b ? xstrdup(p->b) : NULL, .json = p->n ? xstrdup(p->ids[0]) : NULL, .data = p->buf};
    p->buf = (Buf){0};
    pthread_mutex_lock(&a->mu);
    vec_push(&a->arrived, x);
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}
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
    const bool letter = str_eq(kind, "Email");
    int at = -1;
    for (int i = 0; a && jid && *jid == '#' && i < a->shadows.n; i++) if (a->shadows.v[i].temp == atoi(jid + 1) && a->shadows.v[i].type == (letter ? OP_BRING : OP_PUT) && !a->shadows.v[i].copy && a->shadows.v[i].from == to && (letter || str_eq(a->shadows.v[i].kind, kind))) at = i;
    if (at < 0) return NULL;
    Op *o = op_new(letter ? OP_DESTROY : OP_DEL, account);
    o->kind = letter ? NULL : xstrdup(kind);
    if (letter) o->temp = atoi(jid + 1);
    for (int i = 0; letter && i < a->shadows.n; i++) { // where it may lie here, should it have got through: it goes out of all of these
        const Shadow *s = &a->shadows.v[i];
        for (int k = 0; (i == at || (s->type == OP_BOXES && jmap_set_has(&s->ids, jid))) && k < s->add.n; k++) op_id(o, &o->remove, &o->n_remove, account, s->add.v[k]);
    }
    char *was = xstrdup(a->shadows.v[at].from_jid);
    o->back = o->quiet = true;
    op_id(o, &o->jids, &o->n, account, jid);
    Rec *r = xcalloc(1, sizeof *r);
    r->op = o; r->uid = ++last_uid; r->made = time(NULL); r->key = jmap_key_now(); r->own = true;
    mark_ours(a, r);
    shadow_add(a, r); // before the worker has it
    pthread_mutex_lock(&a->mu);
    bool late = false; // made this very moment: then it is a move like any other, the other way
    for (int i = 0; i < a->moved.n; i++) late |= a->moved.v[i].temp == a->shadows.v[at].temp;
    // Written down only when it is to be carried out: that order, and the one that deletes what was moved where it was, would leave it nowhere. Under the lock, as in moved_on, for
    // the worker may forget it as soon as it has it. a->mu comes first, then the lock of the store (store.h)
    if (!late) { jmap_rec_save(a, r); vec_push(&a->incoming, r); pthread_cond_signal(&a->wake); }
    pthread_mutex_unlock(&a->mu);
    if (late) {
        shadow_free(&a->shadows.v[a->shadows.n - 1]);
        a->shadows.n--;
        jmap_rec_free(r);
        hand_on(a); // before what comes now
        free(was);
        return NULL;
    }
    Shadow *s = &a->shadows.v[at];
    bring_off(s);
    s->from = 0, s->off = letter;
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
    for (int i = 0; i < accs.n; i++) for (int k = 0; k < accs.v[i]->shadows.n; k++) { // letters that leave it, and could not be read there any more
        const Shadow *s = &accs.v[i]->shadows.v[k];
        const Acc *from = s->type == OP_BRING && s->from ? acc_of(s->from) : NULL;
        n += from && accs.v[i]->id != id && accs.v[i]->parent != id && (from->id == id || from->parent == id);
    }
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
    const char *jid = e->jid;
    Acc *a = lies_at(e->account, &jid);
    if (a) jmap_job_body(a, jid);
}
void engine_blob(int account, const char *jid, const char *blob, const char *name, const char *type, BlobFn fn, void *user) {
    Acc *a = jid ? lies_at(account, &jid) : acc_of(account);
    if (a && blob) jmap_job_blob(a, blob, name, type, fn, user);
    else fn(NULL, 0, tr("This letter is gone."), user);
}
void engine_draft_blob(int account, const char *jid, const char *blob, const Draft *d, int i, BlobFn fn, void *user) {
    Acc *a = acc_of(account);
    if (a && blob) jmap_job_draft_blob(a, jid, blob, d, i, fn, user);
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
    Acc *a = jid ? lies_at(account, &jid) : NULL;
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
void engine_import(int account, const void *p, size_t n, const char *box, const ImportAs *as, ImportFn fn, void *user) {
    Acc *a = acc_of(account);
    if (a) jmap_job_import(a, p, n, box, as, fn, user);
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

// Where it lies on the server, if it is ours to share
static bool sharable(ShareKind kind, int id, int *account, const char **jid) {
    const Mailbox *b = kind == SHARE_BOX ? box_get(id) : NULL;
    const Calendar *c = kind == SHARE_CALENDAR ? cal_get(id) : NULL;
    const AddressBook *k = kind == SHARE_BOOK ? book_get(id) : NULL;
    const bool may = b ? b->may_share : c ? c->may_share : k && k->may_share;
    *account = b ? b->account : c ? c->account : k ? k->account : 0;
    *jid = b ? b->jid : c ? c->jid : k ? k->jid : NULL;
    const Account *m = account_get(*account);
    return m && !m->parent && m->can_share && may && *jid && **jid && **jid != '#';
}
bool may_share(ShareKind kind, int id) {
    int account;
    const char *jid;
    return sharable(kind, id, &account, &jid);
}
void share_set(ShareKind kind, int id, const char *who, int may, ShareFn fn, void *user) {
    int account;
    const char *jid;
    const bool ok = sharable(kind, id, &account, &jid);
    Acc *a = ok ? acc_of(account) : NULL;
    if (!a) fn(NULL, 0, tr("This cannot be shared."), user);
    else if (account_get(account)->state != ACC_OK) fn(NULL, 0, tr("There is no connection to the server right now."), user);
    else jmap_job_share(a, kind, jid, who, may, fn, user);
}
void share_list(ShareKind kind, int id, ShareFn fn, void *user) { share_set(kind, id, NULL, 0, fn, user); }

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
    if (!a) { model_search_result(token, account, NULL, 0, SEARCH_OFFLINE); return; }
    char *filter = jmap_search_filter(account, query);
    if (!filter) { model_search_result(token, account, NULL, 0, SEARCH_DONE); return; }
    pthread_mutex_lock(&a->mu);
    const int before = a->query ? a->query_token : 0;
    free(a->query);
    a->query = filter;
    a->query_token = token;
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
    if (before && before != token) model_search_result(before, account, NULL, 0, SEARCH_CUT);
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
static void find_with(const char *key, const char *v, size_t n, void *user) { // of a merge whose first half is over: what became of it, for as long as something waits behind it
    (void)v; (void)n;
    for (int i = 0; i < found.n; i++) if (jmap_op_behind(found.v[i].rec->op, key + strlen("op-with/"))) return;
    jmap_strs_add(user, key);
}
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
typedef struct { int account; Held h; } Hold;
static Vec(Hold) holds; // letters for later that the server holds, and their numbers in the outbox (held_note)
static void find_hold(const char *key, const char *v, size_t n, void *user) {
    (void)user;
    int account, at = 0;
    Arena arena = {0};
    const Json *j = json_parse(&arena, v, n);
    if (sscanf(key, "op-held/%d/%n", &account, &at) == 1 && at && key[at] && json_str(j, "id"))
        vec_push(&holds, ((Hold){account, {.email = xstrdup(key + at), .id = xstrdup(json_str(j, "id")), .temp = (int)json_int(j, "temp", 0), .at = json_int(j, "at", 0), .mid = json_str(j, "mid") ? xstrdup(json_str(j, "mid")) : NULL}}));
    arena_free(&arena);
}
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
void jmap_litter_whole(Acc *a, const char *id) { // "2": it goes by its id alone. Looked at as the others are, it would stay for good: it is no draft (900)
    char key[600];
    if (!id || !*id || *id == '#') return;
    jmap_litter_add(a, id);
    litter_key(a->id, id, key);
    jmap_db_put(local, key, "2", 1);
}
bool jmap_litter_is_whole(const Acc *a, const char *id) {
    char key[600];
    Buf b = {0};
    litter_key(a->id, id, key);
    const bool is = jmap_db_get(local, key, &b) && b.n && *b.p == '2';
    buf_free(&b);
    return is;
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
    for (int i = holds.n; i-- > 0;) if (holds.v[i].account == a->id) {
        vec_push(&a->wired, ((Wired){holds.v[i].h.temp, holds.v[i].h.at})); // from the first moment on: without a connection it cannot be taken back
        vec_push(&a->held_late, holds.v[i].h);
        vec_del(&holds, i);
    }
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
static Strs old_notes; // see notes_over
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
// Accounts that were removed, and not everything of them is gone yet: their mail, orders and password. It stands in the list itself, so with the account gone from there
// this is there. By number, which is given only once: the same address added again has another one, and another place for its password
typedef struct { int id; char *slot; bool busy; int parent; } Removed; // slot: see secret_name; "" for what somebody shared. parent: it went with this one; 0: by itself
static Vec(Removed) removed;
static void removed_drop(int i) { free(removed.v[i].slot); vec_del(&removed, i); }
int mail_removing(void) { int n = 0; for (int i = 0; i < removed.n; i++) n += removed.v[i].busy; return n; }
bool mail_removed_left(void) { return removed.n; }
static bool all_read; // what the last run left has been read (jmap_run_unlocked)
static void removed_again(void);
static void look_open(void);
static void keys_look(void);
static void on_keyring(void *user) { // it came, or the person unlocked it: what waits for it need not wait longer
    (void)user;
    if (started && removed.n) look_open();
    if (started) keys_look();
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
// ── Keys that travel in letters ─────────────────────────────────
// With whom the person has them lies in the same store as the rest, one entry for each (pim/pgp_auto.c)
#define PEER_KEY "peer/"
#define PEER_LATE "op-peer/" // "op": see jmap_db_early
extern __typeof(pgp_autocrypt_store) pgp_autocrypt_store __attribute__((weak)); // single tests go without
static pthread_mutex_t peers_mu = PTHREAD_MUTEX_INITIALIZER; // of what follows; whoever has it may use the store
static bool peers_local, peers_there; // there is one, if only in memory; it is open and has been read
static Strs peers, peers_late; // their keys in it
static pthread_t peers_thread;
static bool peers_run;
// When the person removed the last account: whose keys they were is nobody's any more. It stands in the list of accounts, written together with the removal, until it is
// done. That there is no account says nothing by itself: the list may have been lost, and then the person signs in again and wants every key (779)
static _Atomic i64 keys_go;
static void accounts_save(void);
static void run_keys_gone(Acc *none, Post *p) { (void)none; if (started && p->num == atomic_load(&run_no) && !keys_go) accounts_save(); }
static bool peers_open(void) {
    pthread_mutex_lock(&peers_mu);
    const bool is = peers_there;
    pthread_mutex_unlock(&peers_mu);
    return is;
}
static bool peer_get(const char *addr, Buf *out) {
    char key[400];
    snprintf(key, sizeof key, PEER_KEY "%.320s", addr);
    pthread_mutex_lock(&peers_mu);
    const bool ok = peers_there && jmap_db_get(local, key, out);
    pthread_mutex_unlock(&peers_mu);
    return ok;
}
static bool peer_put(const char *addr, const void *p, size_t n) {
    char key[400];
    snprintf(key, sizeof key, PEER_KEY "%.320s", addr);
    pthread_mutex_lock(&peers_mu);
    const bool ok = peers_there;
    if (ok && p) { jmap_db_put(local, key, p, n); if (!jmap_strs_has(&peers, key)) jmap_strs_add(&peers, key); }
    else if (ok) jmap_db_del(local, key);
    pthread_mutex_unlock(&peers_mu);
    return ok;
}
static bool peers_clear(void) {
    pthread_mutex_lock(&peers_mu);
    const bool ok = peers_there;
    for (int i = 0; ok && i < peers.n; i++) jmap_db_del(local, peers.v[i]);
    if (ok) jmap_strs_free(&peers);
    pthread_mutex_unlock(&peers_mu);
    return ok;
}
static bool peers_sure(void) {
    pthread_mutex_lock(&peers_mu);
    const bool ok = peers_there && jmap_db_commit(local, true);
    pthread_mutex_unlock(&peers_mu);
    return ok;
}
// Each run has an entry of its own for him: what an earlier one has noted cannot be read as long as the store is closed, and must not be written over (800)
static u32 peers_run_no;
static bool peer_late(const char *addr, const void *p, size_t n) {
    char key[400];
    const size_t len = (size_t)snprintf(key, sizeof key, PEER_LATE "%.320s", addr);
    pthread_mutex_lock(&peers_mu);
    const bool ok = peers_local;
    for (int i = peers_late.n; ok && !p && i-- > 0;) { // done with: those of all runs. Out of the list as well, it is gone through whenever somebody is asked about
        const char *his = peers_late.v[i];
        if (strncmp(his, key, len) || (his[len] && (his[len] != '#' || strlen(his + len) != 9))) continue;
        jmap_db_del(local, his);
        free(peers_late.v[i]);
        vec_del(&peers_late, i);
    }
    snprintf(key + len, sizeof key - len, "#%08x", peers_run_no);
    if (ok && p) jmap_db_put(local, key, p, n); else if (ok) jmap_db_del(local, key);
    if (ok) jmap_db_commit(local, false);
    pthread_mutex_unlock(&peers_mu);
    if (!p && str_eq(addr, "*") && atomic_exchange(&keys_go, 0)) { // everybody: done
        Post *done = jmap_post_new(NULL, run_keys_gone);
        done->num = atomic_load(&run_no);
        jmap_post_send(done);
    }
    return ok;
}
static bool peer_waits(int i, Buf *out) {
    const i64 go = keys_go;
    if (go && !i && peers_open()) { buf_fmt(out, "fosta-peer 1\naddr *\nat %lld\nafresh 1\n", (long long)go); return true; } // as pim/pgp_auto.c writes it
    i -= go != 0;
    pthread_mutex_lock(&peers_mu);
    const bool ok = peers_there && i < peers_late.n;
    if (ok) jmap_db_get(local, peers_late.v[i], out);
    pthread_mutex_unlock(&peers_mu);
    return ok;
}
static const PeerStore PEERS = {peers_open, peer_get, peer_put, peers_clear, peers_sure, peer_late, peer_waits};
static void find_peer(const char *key, const char *v, size_t n, void *user) { (void)v, (void)n; jmap_strs_add(user, key); }
static void *peers_main(void *user) {
    (void)user;
    pgp_autocrypt_store(&PEERS); // what waited, and the files of earlier versions, go in
    return NULL;
}
// Nobody is signed in who would ask the keyring again: it is looked once more, without a question to the person
static atomic_bool keys_looking;
static void *keys_look_main(void *user) {
    (void)user;
    jmap_unlock_local(false, &quitting);
    atomic_store(&keys_looking, false);
    return NULL;
}
static void keys_look(void) {
    if (!keys_go || accs.n || !local || !jmap_key_answered() || atomic_exchange(&keys_looking, true)) return; // the one who asked at the start waits for it himself
    if (opening) pthread_join(opener, NULL); // he has answered, and is over
    opening = !pthread_create(&opener, NULL, keys_look_main, NULL);
    if (!opening) atomic_store(&keys_looking, false);
}
static void peers_begin(void) { // the store has been read
    pthread_mutex_lock(&peers_mu);
    peers_there = true;
    pthread_mutex_unlock(&peers_mu);
    if (pgp_autocrypt_store && !peers_run) peers_run = !pthread_create(&peers_thread, NULL, peers_main, NULL);
}
static void peers_end(void) { // before the store is closed
    if (peers_run) pthread_join(peers_thread, NULL);
    peers_run = false;
    pthread_mutex_lock(&peers_mu);
    peers_there = peers_local = false;
    jmap_strs_free(&peers);
    jmap_strs_free(&peers_late);
    pthread_mutex_unlock(&peers_mu);
}

// ── Lists of withdrawn certificates ─────────────────────────────
extern __typeof(smime_lists_store) smime_lists_store __attribute__((weak)); // single tests go without
static bool list_get(const char *key, Buf *out) { char k[100]; snprintf(k, sizeof k, "crl/%s", key); return jmap_cache_get(k, out); }
static bool list_put(const char *key, const void *p, size_t n) { char k[100]; snprintf(k, sizeof k, "crl/%s", key); return jmap_cache_put(k, p, n); }
static void run_list_news(void *user) { (void)user; model_changed(CH_CERTS); }
static void list_news(void) { loop_post(run_list_news, NULL); }
static const ListStore LISTS = {list_get, list_put, jmap_web_list, list_news};

static Db *local_db(void) {
    if (!local) {
        dir_cache(); // these remember their path at the first call: here, before there are other threads
        dir_config();
        atomic_store(&quitting, false);
        atomic_store(&answered, false);
        local = jmap_db_memory("local");
        jmap_db_early(local, "op"); // what waits to be sent survives a crash even before the keyring answers
        pthread_mutex_lock(&peers_mu);
        peers_local = true;
        random_bytes(&peers_run_no, sizeof peers_run_no);
        pthread_mutex_unlock(&peers_mu);
        if (pgp_autocrypt_store) pgp_autocrypt_store(&PEERS); // still closed: from now on it is known that there may be more
        if (jmap_anything_kept()) open_files();
        if (smime_lists_store) smime_lists_store(&LISTS);
    }
    return local;
}
static void close_files(void) {
    atomic_store(&quitting, true);
    if (opening) pthread_join(opener, NULL);
    opening = false;
    atomic_fetch_add(&run_no, 1);
    all_read = false;
    while (removed.n) removed_drop(removed.n - 1);
    vec_free(&removed);
    atomic_store(&answered, false);
    peers_end();
    jmap_db_close(local);
    local = NULL;
    jmap_strs_free(&old_notes);
    for (int i = 0; i < found.n; i++) jmap_rec_free(found.v[i].rec); // of accounts that are not in the list
    vec_free(&found);
    for (int i = 0; i < called.n; i++) { free(called.v[i].ref); free(called.v[i].jid); }
    vec_free(&called);
    for (int i = 0; i < subs.n; i++) free(subs.v[i].id);
    for (int i = 0; i < holds.n; i++) { free(holds.v[i].h.email); free(holds.v[i].h.id); free(holds.v[i].h.mid); }
    vec_free(&holds);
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
    snprintf(key, sizeof key, SEALED_KEY "%.40s", mark);
    snprintf(now, sizeof now, "%lld", (long long)time(NULL));
    if (engine_is_demo() || !ended(0)) return;
    jmap_db_put(local_db(), key, now, strlen(now));
    jmap_db_commit(local, false);
}
bool engine_was_sealed(const char *mark) {
    char key[60];
    Buf b = {0};
    snprintf(key, sizeof key, SEALED_KEY "%.40s", mark);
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
static bool accounts_unread; // the list is there and could not be read: it is not written over, the accounts in it are nowhere else
double jmap_accounts_wait = 10; // seconds, until it is tried again
static bool accounts_due; // what is in memory is not on the disk
static int accounts_timer;
static void accounts_later(void *user);
static void accounts_save(void) {
    if (accounts_unread) {
        char to[1200];
        snprintf(to, sizeof to, "%s.unreadable-%lld", accounts_path(), (long long)time(NULL));
        if (rename(accounts_path(), to)) log_msg("engine: cannot set aside %s", accounts_path());
        accounts_unread = false;
    }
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
    if (removed.n) {
        jw_key(&w, "removed"); jw_arr(&w);
        for (int i = 0; i < removed.n; i++) { jw_obj(&w); jw_kint(&w, "id", removed.v[i].id); jw_kstr(&w, "slot", removed.v[i].slot); if (removed.v[i].parent) jw_kint(&w, "parent", removed.v[i].parent); jw_end_obj(&w); }
        jw_end_arr(&w);
    }
    if (keys_go) jw_kint(&w, "forget", keys_go);
    jw_end_obj(&w);
    errno = 0;
    const bool ok = write_file(accounts_path(), w.b.p, w.b.n, 0600), full = !ok && (errno == ENOSPC || errno == EDQUOT);
    if (!ok) log_msg("engine: cannot write %s", accounts_path());
    if (full && !accounts_due && accs.n) model_op_failed(&(Op){.type = OP_KEYWORDS, .account = accs.v[accs.n - 1]->id}, tr("The disk is full. Nothing is kept on this computer until there is room on it."));
    accounts_due = !ok; // said once, and written as soon as it goes
    if (!ok && !accounts_timer) accounts_timer = loop_timer(jmap_accounts_wait, accounts_later, NULL);
    buf_free(&w.b);
}
static void accounts_later(void *user) {
    (void)user;
    accounts_timer = 0;
    if (started && accounts_due) accounts_save();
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
static bool strange(const Acc *a, const Rec *r) { return r->by && *a->email && (a->parent || !str_ieq(r->by, a->email)); } // made in another account, which had this number before the list was lost. No address: one that is removed (removed_again)
static int shadow_by_key(const void *x, const void *y) { return (((const Shadow *)x)->key > ((const Shadow *)y)->key) - (((const Shadow *)x)->key < ((const Shadow *)y)->key); }
static void adopt(Acc *a) { // what the last run did not get done
    bool any = false;
    for (int i = 0; i < found.n; i++) any |= found.v[i].account == a->id && !strange(a, found.v[i].rec);
    names_adopt(a, !any);
    for (int i = 0; i < found.n; i++) if (found.v[i].account == a->id && !strange(a, found.v[i].rec)) jmap_refs_in(a, found.v[i].rec); // before anybody sees them
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < found.n;) {
        if (found.v[i].account != a->id || strange(a, found.v[i].rec)) { i++; continue; }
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
// The finished message of what is neither signed nor encrypted, for the outbox, which sends it once more if it is refused (635). An earlier version kept it only beside the order
static char *open_message(int account, u64 key, const Rec *r) {
    if (r->op->json) return xstrdup(r->op->json);
    char name[80];
    Buf raw = {0};
    snprintf(name, sizeof name, "%d/%llu/-1", account, (unsigned long long)key);
    if (jmap_kept_has(name) && jmap_kept_get(name, &raw)) return raw.p;
    buf_free(&raw);
    return NULL;
}
// Letters whose account is not here: the list was lost, and the person has signed in with another address, or its number was given out again. They go out through nobody else.
// The outbox keeps them, and says why (673). Everything else that such an account had to do stays on the disk
static void tell_sent(const char *key, int temp, Sent how, const char *why);
static Vec(Found) orphans;
static void letters_part(void) { // out of `found`, before anybody takes them up
    for (int i = 0; i < found.n && !accounts_unread;) {
        const Rec *r = found.v[i].rec;
        const Acc *a = acc_of(found.v[i].account);
        bool goes = (r->op->type == OP_SEND || r->op->type == OP_FILED) && r->op->draft && r->op->temp > 0 && !called_off(found.v[i].account, r) && (!a || strange(a, r));
        for (int k = 0; k < removed.n; k++) goes &= removed.v[k].id != found.v[i].account; // its letters have gone with it
        if (goes) { vec_push(&orphans, found.v[i]); vec_del(&found, i); } else i++;
    }
}
static void letters_left(void) { // once the outbox has been read
    static Acc nobody; // only its number is looked at
    for (int i = 0; i < orphans.n; i++) {
        Rec *r = orphans.v[i].rec;
        const int temp = r->op->temp;
        const Sent how = r->submission && !r->outcome ? SENT_YES : r->op->type == OP_FILED || r->submission || r->tried || r->some || jmap_begun(r) ? SENT_DOUBT : SENT_NO;
        char key[60], sent_[60];
        JW w = {0};
        nobody.id = orphans.v[i].account;
        r->key = orphans.v[i].key;
        if (r->op->type == OP_SEND && !r->op->draft->sign && !r->op->draft->encrypt && !r->op->draft->sealed) r->op->draft->sealed = open_message(orphans.v[i].account, orphans.v[i].key, r); // (635)
        if (r->op->type == OP_SEND) model_outgoing(0, temp, r->op->draft, r->made, r->send_at, NULL, NULL); // the last run may have ended before the outbox was written
        model_no_account(temp);
        const char *why = how == SENT_YES ? NULL : how == SENT_DOUBT ? tr("The connection broke while this letter was being sent, and Fosta cannot tell whether it arrived. Ask the recipient before you send it again.")
                                                                   : tr("The account that this letter was written in is no longer here, so it was not sent. Take it back, and send it from another one.");
        jw_obj(&w); jw_kbool(&w, "ok", how == SENT_YES); if (how == SENT_DOUBT) jw_kbool(&w, "doubt", true); jw_kstr(&w, "why", why); jw_end_obj(&w);
        jmap_sent_key(nobody.id, temp, sent_);
        snprintf(key, sizeof key, "op/%d/%llu", nobody.id, (unsigned long long)r->key);
        jmap_db_together(local, true); // as in post_news
        jmap_db_put(local, sent_, w.b.p, w.b.n);
        jmap_db_del(local, key);
        jmap_db_together(local, false);
        buf_free(&w.b);
        tell_sent(sent_, temp, how, why);
        jmap_rec_forget(&nobody, r); // and its files
        jmap_rec_free(r);
    }
    if (orphans.n) jmap_db_commit(local, false);
    vec_free(&orphans);
}
// Which letters were sent, and which were encrypted later, is asked about the copies of open letters that the last run left (compose_keep.c), and they are read after this:
// the last run may be more than 60 days ago. Without the note a letter that has gone would lie open again as if it had not
double jmap_notes_wait = 600; // seconds
static void notes_over(void *run) {
    if (started && local && (int)(intptr_t)run == atomic_load(&run_no)) {
        Strs still = {0}; // that letter may have been sent once more meanwhile
        for (int i = 0; i < old_notes.n; i++) { Buf b = {0}; if (jmap_db_get(local, old_notes.v[i], &b)) find_sealed(old_notes.v[i], b.p, b.n, &still); buf_free(&b); }
        for (int i = 0; i < still.n; i++) {
            const char *letter = strrchr(still.v[i], '/') + 1;
            if (str_starts(still.v[i], "op-back/")) { if (mail_outbox_has(letter)) continue; engine_back_gone(letter, 0, 0); } // one that is open has been asked for since this start (mail_files_back)
            jmap_db_del(local, still.v[i]);
        }
        jmap_db_commit(local, false);
        jmap_strs_free(&still);
        jmap_strs_free(&old_notes);
    }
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
    Strs merged = {0};
    jmap_db_each(local, "op-with/", find_with, &merged);
    jmap_db_each(local, "op-ref/", find_name, NULL);
    jmap_db_each(local, "op-sub/", find_sub, NULL);
    jmap_db_each(local, "op-gone/", find_sub, &subs);
    jmap_db_each(local, "op-held/", find_hold, NULL);
    jmap_db_each(local, SEALED_KEY, find_sealed, &old_notes);
    jmap_db_each(local, "op-posted/", find_sealed, &old_notes);
    jmap_db_each(local, "op-back/", find_sealed, &old_notes);
    if (old_notes.n) loop_timer(jmap_notes_wait, notes_over, (void *)(intptr_t)p->num);
    jmap_db_each(local, "op-sent/", find_news, &news);
    Backs backs = {0};
    jmap_db_each(local, "op-posted/", find_back, &backs);
    Strs doubts = {0};
    jmap_db_each(local, "op-doubt/", find_doubt, &doubts);
    pthread_mutex_lock(&peers_mu); // a letter that is read just now may be noting something
    jmap_db_each(local, PEER_KEY, find_peer, &peers);
    jmap_db_each(local, PEER_LATE, find_peer, &peers_late);
    pthread_mutex_unlock(&peers_mu);
    jmap_db_loaded(local);
    for (int i = 0; i < merged.n; i++) jmap_db_del(local, merged.v[i]);
    jmap_strs_free(&merged);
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
        bool over = r->said; // on a full disk
        for (int k = 0; k < news.n; k++) over |= news.v[k].temp == r->op->temp && news.v[k].how != SENT_YES;
        if (!over || !a || (r->op->type != OP_SEND && r->op->type != OP_FILED)) { i++; continue; }
        r->key = found.v[i].key;
        jmap_db_together(local, true);
        for (int k = -1; k < (r->outcome ? r->replaces.n : 0); k++) { // its draft goes, as after every one in doubt, if it still is one; and the copies for Bcc
            const char *left = k < 0 ? r->email_jid : r->replaces.v[k];
            if (!left || *left == '#') continue;
            litter_key(a->id, left, key);
            jmap_db_put(local, key, "1", 1);
            vec_push(&subs, ((Sub){a->id, xstrdup(left), true}));
        }
        snprintf(key, sizeof key, "op/%d/%llu", a->id, (unsigned long long)r->key);
        jmap_db_del(local, key);
        jmap_db_together(local, false);
        jmap_rec_forget(a, r); // and its files
        jmap_rec_free(r);
        vec_del(&found, i);
    }
    for (int i = 0; i < found.n; i++) next_id = MAX(next_id, found.v[i].account < 1 << 30 ? found.v[i].account + 1 : next_id);
    if (found.n) qsort(found.v, (size_t)found.n, sizeof *found.v, by_key);
    for (int i = 0; i < found.n; i++) { // every number that still means something, before a new one is given out
        const Rec *r = found.v[i].rec;
        model_temp_used(r->op->temp); model_temp_used(-r->draft_id);
        for (int k = 0; k < r->op->n; k++) if (*r->op->jids[k] == '#') model_temp_used(atoi(r->op->jids[k] + 1));
    }
    for (int i = 0; i < called.n; i++) model_temp_used(atoi(called.v[i].ref + (str_starts(called.v[i].ref, "#draft") ? 6 : 1)));
    for (int i = 0; i < news.n; i++) model_temp_used(news.v[i].temp);
    letters_part();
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
        if (!r->op->draft->sign && !r->op->draft->encrypt) g.d.sealed = open_message(found.v[i].account, found.v[i].key, r);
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
    Vec(Op *) lost = {0}; // Encrypt was switched on, and the run ended between that word (engine_sealed) and the order to take the open draft back: it is given now.
    for (int i = 0; i < found.n; i++) { // Not left to the composer: there may be no copy of the letter any more, and the draft would wait for good (583)
        const Op *was = found.v[i].rec->op;
        if (was->type != OP_DRAFT || !was->draft || !was->draft->mark || !acc_of(found.v[i].account) || !engine_was_sealed(was->draft->mark)) continue;
        bool there = false;
        for (int k = 0; k < found.n && !there; k++) there = found.v[k].rec->op->type == OP_WITHDRAW && found.v[k].account == found.v[i].account && found.v[k].key > found.v[i].key && str_eq(found.v[k].rec->op->name, was->draft->mark);
        for (int k = 0; k < lost.n && !there; k++) there = lost.v[k]->account == found.v[i].account && str_eq(lost.v[k]->name, was->draft->mark);
        if (there) continue;
        Op *o = op_new(OP_WITHDRAW, found.v[i].account);
        o->name = xstrdup(was->draft->mark);
        vec_push(&lost, o);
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
    for (int i = 0; i < lost.n; i++) engine_push(lost.v[i]);
    vec_free(&lost);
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
    letters_left();
    if (news.n) jmap_db_commit(local, false);
    vec_free(&news);
    all_read = true;
    peers_begin();
    removed_again();
    for (int i = 0; i < backs.n; i++) for (int k = 0; k < backs.v[i].files && (backs.v[i].back || mail_outbox_has(backs.v[i].letter)); k++) { // it is open again, or can still be taken back
        char name[80];
        kept_back_name(backs.v[i].letter, backs.v[i].sent, k, name), jmap_strs_add(&kept, name);
    }
    vec_free(&backs);
    jmap_db_each(local, "op-back/", find_copies, &kept);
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
    set_text(&m->error, NULL), m->told = m->news = false, account_unsay(m, NULL);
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
    for (int i = 0; i < a->arrived.n; i++) { Arrived *x = &a->arrived.v[i]; free(x->blob); free(x->err); free(x->jid); free(x->account); free(x->json); buf_free(&x->data); }
    vec_free(&a->arrived);
    char *all[] = {a->email, a->name, a->url, a->user, a->login, a->jid, a->why, a->query, a->ignored_state, a->my_url, a->my_user, a->whose, a->refusal_said};
    for (int i = 0; i < COUNT(all); i++) free(all[i]);
    for (int i = 0; i < T_COUNT; i++) { free(a->pushed[i]); free(a->state[i]); jmap_set_free(&a->known[i]); }
    for (int i = 0; i < a->incoming.n; i++) jmap_rec_free(a->incoming.v[i]);
    for (int i = 0; i < a->refused.n; i++) jmap_rec_free(a->refused.v[i]);
    for (int i = 0; i < a->ops.n; i++) jmap_rec_free(a->ops.v[i]);
    for (int i = 0; i < a->boxes.n; i++) { Box *b = &a->boxes.v[i]; free(b->jid); free(b->name); free(b->role); free(b->parent); }
    for (int i = 0; i < a->held.n; i++) { free(a->held.v[i].email); free(a->held.v[i].id); free(a->held.v[i].mid); }
    for (int i = 0; i < a->held_late.n; i++) { free(a->held_late.v[i].email); free(a->held_late.v[i].id); free(a->held_late.v[i].mid); }
    vec_free(&a->held_late);
    for (int i = 0; i < a->ages.n; i++) free(a->ages.v[i].id);
    vec_free(&a->ages);
    for (int i = 0; i < a->refs.n; i++) { free(a->refs.v[i].ref); free(a->refs.v[i].jid); }
    jmap_set_free(&a->made); jmap_set_free(&a->uids); jmap_set_free(&a->uid_of); jmap_strs_free(&a->lacking); jmap_set_free(&a->photos); jmap_set_free(&a->shown); jmap_set_free(&a->looked); jmap_set_free(&a->nothing); jmap_set_free(&a->buried); jmap_set_free(&a->broken); jmap_strs_free(&a->reread); jmap_strs_free(&a->unsure); jmap_strs_free(&a->gone_boxes); jmap_strs_free(&a->mine); jmap_strs_free(&a->litter); jmap_strs_free(&a->litter_late); vec_free(&a->taken); vec_free(&a->wired); jmap_uploads_forget(a); vec_free(&a->ups);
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
static void numbers_seen(void) { // a number that has something on the disk is given to nobody else, whatever the list of accounts says, or if there is none any more (673)
    DIR *d = opendir(dir_data());
    for (struct dirent *e; d && (e = readdir(d));) { int n; if (sscanf(e->d_name, "mail-%d.log", &n) == 1 && n > 0 && n < 1 << 30) next_id = MAX(next_id, n + 1); }
    if (d) closedir(d);
}
static int number_before(const char *email) { // the list was lost, and the same person signs in again: what waits in that account goes on
    for (int i = 0; i < found.n; i++) {
        const int n = found.v[i].account;
        bool is = n > 0 && !acc_of(n) && found.v[i].rec->by && str_ieq(found.v[i].rec->by, email);
        for (int k = 0; k < removed.n; k++) is &= removed.v[k].id != n;
        if (is) return n;
    }
    return 0;
}
void engine_start(void) {
    if (started || engine_is_demo()) return;
    ended(INFINITY); // the last run may still wait for its disk
    started = true;
    local_db();
    Buf b = {0};
    Arena arena = {0};
    accounts_due = false;
    accounts_unread = !access(accounts_path(), F_OK);
    keys_go = 0;
    if (read_file(accounts_path(), &b)) {
        const Json *j = json_parse(&arena, b.p, b.n), *list = json_get(j, "accounts");
        accounts_unread = !list;
        if (list) keys_go = json_int(j, "forget", 0);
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
        const Json *gone = json_get(j, "removed");
        for (const Json *x = gone && gone->type == J_ARR ? gone->child : NULL; x; x = x->next) {
            const int id = (int)CLAMP(json_int(x, "id", 0), 0, 1 << 30);
            if (id <= 0 || !json_str(x, "slot") || acc_of(id)) continue;
            next_id = MAX(next_id, id + 1);
            vec_push(&removed, ((Removed){id, xstrdup(json_str(x, "slot")), false, (int)CLAMP(json_int(x, "parent", 0), 0, 1 << 30)}));
        }
    }
    arena_free(&arena);
    buf_free(&b);
    numbers_seen();
    if (removed.n && !jmap_anything_kept()) look_open(); // else when the files are read. Here only a password can be left ("Delete everything")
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
static void blobs_gone(int id) {
    char key[40];
    snprintf(key, sizeof key, "vacation-%d", id);
    engine_save_blob(key, NULL);
    snprintf(key, sizeof key, "sieve-%d", id);
    engine_save_blob(key, NULL);
}
// Texts, attachments and sources that were read. Nothing says whose they are, their names are hashes; but it is only a cache, and what others need of it comes again
static bool cache_emptied(void) {
    char path[1500];
    snprintf(path, sizeof path, "%.1100s/blobs", dir_cache());
    DIR *d = opendir(path);
    bool ok = d || errno == ENOENT;
    for (struct dirent *e; d && (e = readdir(d));) {
        if (str_eq(e->d_name, ".") || str_eq(e->d_name, "..")) continue;
        snprintf(path, sizeof path, "%.1100s/blobs/%.255s", dir_cache(), e->d_name);
        ok &= !unlink(path) || errno == ENOENT;
    }
    if (d) closedir(d);
    return ok;
}
static void *reap(void *user) {
    dirs_stay(NULL); // the demo may begin before this is over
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
    jmap_held_known(a);
    jmap_held_forget(a);
    char key[40];
    snprintf(key, sizeof key, "op-whose/%d", a->id); jmap_db_del(local, key);
    snprintf(key, sizeof key, "op-were/%d", a->id); jmap_db_del(local, key);
    Post *p = jmap_post_new(NULL, jmap_run_removed);
    p->uid = (u64)a->id;
    p->num = atomic_load(&run_no);
    acc_end(a, true);
    jmap_db_remove(file);
    // With the keyring closed nobody knows yet what the last run has left of it
    bool all = (!jmap_db_in_memory(local) || !jmap_anything_kept()) && jmap_db_commit(local, false) && mail_to_disk();
    all &= cache_emptied();
    if (cred) all &= jmap_cred_forget(cred, &quitting);
    jmap_cred_drop(cred);
    p->flag = all;
    jmap_post_send(p);
    pthread_mutex_lock(&reap_mu);
    reaping--;
    pthread_cond_broadcast(&reap_cv);
    pthread_mutex_unlock(&reap_mu);
    return NULL;
}
static void reap_start(Acc *a) {
    pthread_mutex_lock(&reap_mu);
    reaping++;
    pthread_mutex_unlock(&reap_mu);
    pthread_t t;
    if (pthread_create(&t, NULL, reap, a)) reap(a);
    else pthread_detach(t);
}
void jmap_run_removed(Acc *none, Post *p) {
    (void)none;
    if (!started || p->num != atomic_load(&run_no)) return; // the next run does it once more
    for (int i = removed.n; i-- > 0;) {
        if ((u64)removed.v[i].id != p->uid) continue;
        removed.v[i].busy = false; // something stays, as a password in a closed keyring: when that opens, or at the next start
        if (p->flag) removed_drop(i), accounts_save();
    }
}
static void removed_again(void) { // the way of engine_remove_account, for an account that is nothing but its number any more
    for (int i = 0; i < removed.n; i++) {
        Removed *x = &removed.v[i];
        if (x->busy) continue;
        x->busy = true;
        Acc *a = acc_new(x->id, "", "", "", "", 0, jmap_cred_new(x->slot, NULL, false, NULL));
        if (*x->slot || x->parent) outbox_account_gone(x->id); // said for each: whose the shared ones were the model does not know in this run
        if (!*x->slot) a->parent = -1; // it has no password of its own
        model_account_gone(x->id);
        blobs_gone(x->id);
        adopt(a);
        reap_start(a);
    }
}
// What is left may be a password in a closed keyring. The signal comes also when one is locked, and a deletion would ask for its password right then: so it is looked at first,
// on a thread, and gone on with only when nobody has to be asked
void jmap_run_open(Acc *none, Post *p) {
    (void)none;
    if (started && p->num == atomic_load(&run_no) && (all_read || !jmap_anything_kept())) removed_again();
}
static void *look_open_main(void *run) {
    if (!secret_unlocked()) return NULL;
    Post *p = jmap_post_new(NULL, jmap_run_open);
    p->num = (int)(intptr_t)run;
    jmap_post_send(p);
    return NULL;
}
static void look_open(void) {
    pthread_t t;
    if (!pthread_create(&t, NULL, look_open_main, (void *)(intptr_t)atomic_load(&run_no))) pthread_detach(t);
}
static void *end_all(void *none) {
    (void)none;
    dirs_stay(NULL); // as in reap
    if (smime_lists_store) smime_lists_store(NULL); // nobody asks the web for one any more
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
    if (accounts_due) accounts_save(); // the last chance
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
    jmap_set_free(&moving);
    bursts = burst_all = 0;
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
    const int before = old ? old->id : number_before(email), id = before ? before : next_id++;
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
    if (all_read) letters_part(), letters_left(); // now it is known who is not here any more
    model_changed(CH_ACCOUNTS);
    return id;
}
static bool by_server; // it is no longer shared; otherwise the person does not want to see it
static int with_parent; // or it goes with the account through which it was shared, and so do the letters that wait in it
void engine_remove_account(int id) {
    Acc *a = acc_of(id);
    if (!a) return;
    for (int i = accs.n; i-- > 0;) { // first what hangs on it
        if (i >= accs.n || accs.v[i]->parent != id) continue;
        bool was = by_server;
        by_server = true, with_parent = id;
        account_remove(accs.v[i]->id); // comes back here
        by_server = was, with_parent = 0;
    }
    Acc *up = a->parent ? acc_of(a->parent) : NULL;
    if (up && !by_server) jmap_strs_add(&up->without, a->jid);
    for (int i = 0; i < accs.n; i++) if (accs.v[i] == a) { vec_del(&accs, i); break; }
    for (int i = 0; i < a->shadows.n; i++) { // letters that were to come here are shown where they still lie
        const Shadow *s = &a->shadows.v[i];
        Acc *old = s->type == OP_BRING && s->from && !s->copy ? acc_of(s->from) : NULL;
        if (!old) continue;
        Buf b = {0};
        buf_fmt(&b, "M%s", s->from_jid);
        bring_off(&a->shadows.v[i]);
        pthread_mutex_lock(&old->mu);
        vec_push(&old->again, b.p);
        pthread_cond_signal(&old->wake);
        pthread_mutex_unlock(&old->mu);
    }
    jmap_leaving_end(id, 0);
    vec_push(&removed, ((Removed){id, a->parent ? xstrdup("") : secret_name(a->email, id), true, with_parent}));
    if (!accs.n && !by_server && pgp_autocrypt_store) keys_go = time(NULL);
    accounts_save();
    sync_path(dir_data()); // its name too, before anything is deleted
    blobs_gone(id);
    acc_interrupt(a);
    reap_start(a);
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
