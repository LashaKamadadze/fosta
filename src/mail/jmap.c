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
#include <limits.h>
#include <math.h>
#include <limits.h>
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
// Everybody who was made here in the last 60 days has one, and an address book brings 20,000: found by a table, which is made anew after one of them has gone. Under mu. -1: it has none
static int ref_place(Acc *a, const char *ref) {
    if (a->ref_known > a->refs.n) a->ref_known = 0; // see refs_less
    if ((u32)a->refs.n * 2 >= a->ref_cap) a->ref_cap = (u32)a->refs.n * 4 + 64, a->ref_at = xrealloc(a->ref_at, a->ref_cap * sizeof *a->ref_at), a->ref_known = 0;
    if (!a->ref_known) memset(a->ref_at, 0, a->ref_cap * sizeof *a->ref_at);
    #define PROBE(what) u32 at = (u32)((hash_str(what) * 0x9E3779B97F4A7C15u >> 32) % a->ref_cap); while (a->ref_at[at] && !str_eq(a->refs.v[a->ref_at[at] - 1].ref, what)) at = (at + 1) % a->ref_cap
    for (; a->ref_known < a->refs.n; a->ref_known++) { PROBE(a->refs.v[a->ref_known].ref); a->ref_at[at] = a->ref_known + 1; } // of two the newer one
    PROBE(ref);
    #undef PROBE
    return a->ref_at[at] - 1;
}
static void refs_less(Acc *a, int i) { free(a->refs.v[i].ref); free(a->refs.v[i].jid); vec_del(&a->refs, i); a->ref_known = INT_MAX; }
char *jmap_ref_find(Acc *a, const char *ref) {
    if (!ref || *ref != '#') return ref ? xstrdup(ref) : NULL;
    const char *is = ref;
    char *out = NULL;
    pthread_mutex_lock(&a->mu);
    for (int far = 0; is && *is == '#' && far < 8; far++) { // "#17" may have become "#25": the same draft, saved by a later run
        const char *next = NULL;
        const int i = ref_place(a, is);
        if (i >= 0) next = a->refs.v[i].jid;
        is = next;
    }
    if (is && *is != '#') out = xstrdup(is);
    pthread_mutex_unlock(&a->mu);
    return out;
}
static void ref_key(int account, const char *ref, char out[80]) { snprintf(out, 80, "op-ref/%d/%.40s", account, ref); }
// "#f" and the mark of a file (OutFile.mark): under which name its bytes lie now, see jmap_file_is
#define FILE_REF "#f"
enum { FILE_REF_LEN = 2 + FILE_MARK };
static bool ref_lasts(const char *ref) { // "#17", "#draft17", "#there17", "#ended17"; not "#inbox", which every run finds out itself
    if (str_starts(ref, FILE_REF) && strlen(ref) == FILE_REF_LEN) return true;
    const char *n = ref + (str_starts(ref, "#draft") || str_starts(ref, "#there") || str_starts(ref, "#ended") ? 6 : 1);
    return *n && !n[strspn(n, "0123456789")];
}
void jmap_ref_set(Acc *a, const char *ref, const char *jid) { // jid NULL: forget it
    pthread_mutex_lock(&a->mu);
    for (int i; (i = ref_place(a, ref)) >= 0;) refs_less(a, i);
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

static void refs_none(Acc *a) { // all of them, and on the disk as well
    pthread_mutex_lock(&a->mu);
    typeof(a->refs) all = a->refs;
    a->refs.v = NULL, a->refs.n = a->refs.cap = 0, a->ref_known = INT_MAX;
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < all.n; i++) {
        char key[80];
        if (ref_lasts(all.v[i].ref)) ref_key(a->id, all.v[i].ref, key), jmap_db_del(jmap_ops_db(), key);
        free(all.v[i].ref); free(all.v[i].jid);
    }
    vec_free(&all);
}
// A draft that is saved anew has its files under new names, and the old ones go with the version before. Whoever still says an old one (the copy of an open letter on
// this disk, after a sudden end) finds the bytes by the mark, and by nothing else: another file may have the same name, size and place
void jmap_file_is(Acc *a, const char *mark, const char *is) { // on the worker's thread
    enum { MOST = 1000 };
    char ref[FILE_REF_LEN + 1];
    Strs over = {0};
    int n = 0;
    snprintf(ref, sizeof ref, FILE_REF "%s", mark);
    pthread_mutex_lock(&a->mu);
    for (int i = a->refs.n; i-- > 0;) if (str_starts(a->refs.v[i].ref, FILE_REF) && strlen(a->refs.v[i].ref) == FILE_REF_LEN && ++n >= MOST) jmap_strs_add(&over, a->refs.v[i].ref); // the oldest
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < over.n; i++) jmap_ref_set(a, over.v[i], NULL);
    jmap_ref_set(a, ref, is);
    jmap_strs_free(&over);
}
char *jmap_file_now(Acc *a, const char *mark) { // malloc'd; NULL: it has no name that we know of
    char ref[FILE_REF_LEN + 1];
    snprintf(ref, sizeof ref, FILE_REF "%s", mark ? mark : "");
    return mark ? jmap_ref_find(a, ref) : NULL;
}

void jmap_ref_lost(Acc *a, const char *jid) {
    pthread_mutex_lock(&a->mu);
    for (int i = a->refs.n; i-- > 0;)
        if (!ref_lasts(a->refs.v[i].ref) && str_eq(a->refs.v[i].jid, jid)) refs_less(a, i);
    pthread_mutex_unlock(&a->mu);
}

// ── Posts ───────────────────────────────────────────────────────
static bool heirs(void (*run)(Acc *, Post *)) {
    return run == jmap_run_op_done || run == jmap_run_op_failed || run == jmap_run_made || run == jmap_run_sent || run == jmap_run_begun || run == jmap_run_draft_news || run == jmap_run_draft_files || run == jmap_run_bring || run == jmap_run_brought || run == jmap_run_twice || run == jmap_run_said;
}
Post *jmap_post_new(const Acc *a, void (*run)(Acc *, Post *)) {
    Post *p = xcalloc(1, sizeof *p);
    p->gen = a ? a->gen : 0;
    p->run = run;
    p->heir = heirs(run);
    return p;
}
void jmap_post_drop(Post *p) {
    for (int i = 0; i < p->mails.n; i++) jmap_mail_free(&p->mails.v[i]);
    vec_free(&p->mails);
    buf_free(&p->buf);
    for (int i = 0; i < p->shares.n; i++) principal_drop((Principal *)p->shares.v[i].who);
    vec_free(&p->shares);
    arena_free(&p->arena);
    free(p);
}
static void post_run(void *user) {
    Post *p = user;
    if (started || !p->gen) p->run(!p->gen ? NULL : p->heir ? acc_heir(p->gen) : acc_gen(p->gen), p);
    else if (p->images) p->run(NULL, p);
    jmap_post_drop(p);
}
void jmap_post_send(Post *p) { loop_post(post_run, p); }

static void set_text(char **p, const char *s) { char *n = s ? xstrdup(s) : NULL; free(*p); *p = n; }
static void bring_awake(const Acc *from);
static bool copies_late; // some that an earlier run has ordered are not shown yet
static bool mail_here(Acc *a, const char *jid);
static bool mail_kept_here(Acc *a, const char *jid);
static void run_state(Acc *a, Post *p) {
    Account *m = a ? account_get(a->id) : NULL;
    if (!m) return;
    if (p->kind == ACC_OK && m->state != ACC_OK) bring_awake(a);
    m->state = (AccState)p->kind;
    m->proxy = p->flag;
    if (p->a && m->told) set_text(&a->refusal_said, m->error); // the trouble goes first, and what was refused comes back when it is over
    if (!p->a && !m->told && a->refusal_said) { set_text(&m->error, a->refusal_said); m->told = true; set_text(&a->refusal_said, NULL); }
    if (p->a || !m->told) set_text(&m->error, p->a), m->told = m->news = false; // that it is connected does not take back what was refused a moment ago
    if (!p->a) m->news = m->says.n > 0; // what no window had shown when the trouble came
    model_changed(CH_ACCOUNTS);
}
void jmap_run_unsaid(Acc *a, Post *p) { // what was told is not so any more
    Account *m = a ? account_get(a->id) : NULL;
    if (a && str_eq(a->refusal_said, p->a)) set_text(&a->refusal_said, NULL);
    if (m) account_unsay(m, p->a), m->news &= m->says.n > 0, model_heard(a->id);
    if (!m || !m->told || !str_eq(m->error, p->a)) return;
    set_text(&m->error, NULL), m->told = false;
    model_changed(CH_ACCOUNTS);
}
void jmap_post_state(Acc *a, AccState st, const char *why) {
    Post *p = jmap_post_new(a, run_state);
    p->kind = (int)st;
    p->flag = st == ACC_OFFLINE && a->http && http_proxied(a->http);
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
static u64 shadows_now = 1; // another number whenever one comes or goes, or is about something more
static u64 named_now = 1;   // the same, but not where one of very many is done
static void shadow_free(Shadow *s);
// One is done. Of 20,000 not each may move all the others: then it stays where it is, about nothing and nobody, until half of them are such
enum { SHADOW_OVER = 99 };
static void shadow_over(Acc *a, int i) {
    enum { FEW = 256 };
    const u64 uid = a->shadows.v[i].uid; // stays, for shadow_at
    shadow_free(&a->shadows.v[i]);
    a->shadows.v[i] = (Shadow){.type = SHADOW_OVER, .uid = uid};
    a->over++, shadows_now++;
    if (a->shadows.n > FEW && a->over * 2 < a->shadows.n) return;
    int n = 0;
    for (int k = 0; k < a->shadows.n; k++) if (a->shadows.v[k].type != SHADOW_OVER) a->shadows.v[n++] = a->shadows.v[k];
    a->shadows.n = n, a->over = 0, named_now++;
}
// False: none of them is about this one. Every letter and card that comes asks, and there may be 20,000. True: one is, or was a moment ago, and they have to be asked themselves
static bool is_named(Acc *a, const char *id) {
    if (a->named_at != named_now) {
        jmap_set_free(&a->named);
        for (int i = 0; i < a->shadows.n; i++) { const Set *s = &a->shadows.v[i].ids; for (u32 k = 0; k < s->cap; k++) if (s->v[k] && jmap_set_at(s, k)) jmap_set_add(&a->named, s->v[k]); }
        a->named_at = named_now;
    }
    return jmap_set_has(&a->named, id);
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
static void goes_as(const Acc *a, const char *ref, const char *jid, bool theirs) { // "#17" has its id: whoever takes it further on says that one. theirs: it had been here before, and stays
    for (int i = 0; i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) {
            Shadow *s = &accs.v[i]->shadows.v[k];
            if (s->type != OP_BRING || s->from != a->id || !str_eq(s->from_jid, ref)) continue;
            if (!s->copy) goes(a->id, ref, NULL, 0);
            if (theirs) s->copy = s->shown = true;
            if (!s->copy) goes(a->id, jid, accs.v[i], s->temp);
            free(s->was);
    free(s->from_jid);
            s->from_jid = xstrdup(jid);
            jmap_leaving_named(accs.v[i]->id, s->key, jid);
        }
}
static void leaves_as(const Acc *a, const char *ref, const char *jid) { // the same of a contact or an event that moves: under "#17" nobody would know it in what the server tells, and it would be shown here as well
    for (int i = 0; i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) {
            Shadow *s = &accs.v[i]->shadows.v[k];
            if (s->type == OP_PUT && s->from == a->id && str_eq(s->from_jid, ref)) free(s->from_jid), s->from_jid = xstrdup(jid);
        }
}
static void event_drop(Acc *a, const char *jid, const char *const *keep, int n);
static void go_by_name(void) { // what an earlier run has ordered may say "#17" for a letter that has its id by now
    for (int i = 0; i < accs.n; i++)
        for (int k = 0; k < accs.v[i]->shadows.n; k++) {
            const Shadow *s = &accs.v[i]->shadows.v[k];
            Acc *from = s->type == OP_BRING && s->from && *s->from_jid == '#' ? acc_of(s->from) : NULL;
            char *ref = from ? xstrdup(s->from_jid) : NULL, *is = from ? jmap_ref_find(from, ref) : NULL;
            if (is) goes_as(from, ref, is, jmap_ref_marked(from, "there", ref));
            free(ref); free(is);
            Acc *old = s->type == OP_PUT && s->from && *s->from_jid == '#' ? acc_of(s->from) : NULL;
            char *now = old ? jmap_ref_find(old, s->from_jid) : NULL;
            if (now) { // what the disk had of the old one may have been shown by now
                set_text(&accs.v[i]->shadows.v[k].from_jid, now), shadows_now++;
                if (str_eq(s->kind, "ContactCard")) model_contact_gone(old->id, now); else if (str_eq(s->kind, "CalendarEvent")) event_drop(old, now, NULL, 0), model_event_gone(old->id, now);
            }
            free(now);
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
static bool waiting_ops(Acc *a, Arena *arena, Mail *m) { // false: it is being destroyed, or replaced
    if (!is_named(a, m->jid)) return true;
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
static bool waits_for(Acc *a, const Mail *m) {
    for (int i = 0; is_named(a, m->jid) && i < a->shadows.n; i++) if (jmap_set_has(&a->shadows.v[i].ids, m->jid)) return true;
    return false;
}
static void tally(Acc *a, const Mail *m, int by) {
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
static void named_as(Acc *a, const char *ref, const char *jid, bool theirs) { // the server speaks of it by this name from now on. theirs: it had been here before, and stays: what is to go is what was to be made
    for (int i = 0; i < a->shadows.n; i++) if (jmap_set_has(&a->shadows.v[i].ids, ref) && !(theirs && a->shadows.v[i].type == OP_DESTROY)) jmap_set_add(&a->shadows.v[i].ids, jid), shadows_now++, named_now++;
}
static u64 came_by(const Mail *m) { // the order of ours that has made it, as long as that is not over. 0: it says none
    for (int i = 0; i < m->n_kw; i++) if (str_istarts(m->kw[i], CAME_KEYWORD)) return strtoull(m->kw[i] + strlen(CAME_KEYWORD), NULL, 16);
    return 0;
}
static bool arriving(Acc *a, const Mail *m, bool disk) { // disk: known since an earlier run. An order that was not even tried then has brought nothing
    const u64 by = came_by(m);
    if (model_find(a->id, m->jid)) return false;
    for (int i = 0; i < a->shadows.n; i++) if (a->shadows.v[i].type == OP_DESTROY && jmap_set_has(&a->shadows.v[i].ids, m->jid)) return false; // one that looks like it, and is about to go
    for (int i = 0; i < a->shadows.n; i++) {
        Shadow *s = &a->shadows.v[i];
        if (by && by == s->key && s->copy && !s->shown && !s->off) return false; // a copy from an earlier run: nothing stands for it yet, and this is it
        if (s->type != OP_BRING || !(s->from || s->off) || (by && by != s->key) || (disk && s->late && !s->tried) || jmap_strs_has(&s->before, m->jid) || (s->hid && !str_eq(s->hid, m->jid)) || !jmap_as_long((i64)m->e.size, s->size) || !str_eq(s->subject, m->e.subject ? m->e.subject : "") || !(s->mid && m->e.message_id ? str_eq(s->mid, m->e.message_id) : s->date == m->e.date)) continue;
        char ref[16], *box = s->add.n ? jmap_ref_find(a, s->add.v[0]) : NULL;
        snprintf(ref, sizeof ref, "#%d", s->temp);
        bool in = false;
        for (int k = 0; k < m->n_boxes; k++) in |= str_eq(m->boxes[k], box);
        free(box);
        char *is = jmap_ref_find(a, ref);
        Acc *from = acc_of(s->from);
        const char *lies = s->from_jid;
        Acc *src = from ? lies_at(s->from, &lies) : NULL;
        const bool stands = s->off || model_find(a->id, ref) || goes_to(a->id, ref, (char[16]){0}) || (!s->shown && !is && src && mail_here(src, lies)); // or it will in a moment, when that account has told of it (jmap_run_mails, copies_shown). Or it has gone on from here already
        free(is);
        if ((!in && !by) || !stands) continue; // by its mark it is the one wherever it lies by now
        set_text(&s->hid, m->jid);
        return true;
    }
    return false;
}
// A copy that an earlier run has ordered, and that is not made yet: it stands there like one that was ordered just now
static void copies_shown(void) {
    copies_late = false;
    for (int i = 0; i < accs.n; i++) for (int k = 0; k < accs.v[i]->shadows.n; k++) {
        Shadow *s = &accs.v[i]->shadows.v[k];
        if (s->type != OP_BRING || !s->copy || s->shown || !s->from) continue;
        if (s->came) { s->shown = true; continue; }
        char at[16], ref[16];
        Acc *b = accs.v[i], *from = acc_of(s->from), *on = goes_to(s->from, s->from_jid, at), *next;
        const Acc *has = on ? on : from;
        char *is = has ? jmap_ref_find((Acc *)has, on ? at : s->from_jid) : NULL;
        const Email *e = has ? model_find(has->id, on ? at : s->from_jid) : NULL;
        if (!e && is) e = model_find(has->id, is);
        free(is);
        if (!e) { copies_late |= from != NULL; continue; } // that account has not told of it yet
        s->shown = true;
        snprintf(ref, sizeof ref, "#%d", s->temp);
        is = jmap_ref_find(b, ref);
        const bool there = is && (model_find(b->id, is) || mail_kept_here(b, is) || jmap_ref_marked(b, "ended", ref));
        Arena arena = {0};
        Mail m = {.jid = is ? is : ref, .boxes = s->add.v, .n_boxes = s->add.n};
        m.kw = model_words(e, &arena, &m.n_kw);
        overlay(&m.kw, &m.n_kw, &arena, &s->words, &s->remove);
        bool stays = !there && !model_find(b->id, ref) && waiting_ops(b, &arena, &m);
        if (stays && is) m.jid = ref, stays = waiting_ops(b, &arena, &m), m.jid = is;
        for (char name[16]; stays && (next = goes_once(b->id, m.jid, name)); b = next) { // it was moved on
            const Shadow *step = bringing(next, name);
            if (!step) { stays = false; break; }
            m.jid = arena_strndup(&arena, name, strlen(name)), m.boxes = step->add.v, m.n_boxes = step->add.n;
            overlay(&m.kw, &m.n_kw, &arena, &step->words, &step->remove);
            stays = waiting_ops(next, &arena, &m);
        }
        if (stays) model_letter_copied(e->id, b->id, m.jid, m.boxes, m.n_boxes, m.kw, m.n_kw);
        free(is);
        arena_free(&arena);
    }
}
static void move_str(char **to, char **from) { free(*to); *to = *from; *from = NULL; }
static void move_addrs(Addrs *to, Addrs *from) { addrs_free(to); *to = *from; *from = (Addrs){0}; }
static int steps_to(const Acc *a, const char *jid, const char *ref) { // how many orders bring it there
    char at[600], next[16];
    int n = 0;
    snprintf(at, sizeof at, "%.590s", jid);
    for (Acc *to; n < 100 && (to = goes_once(a->id, at, next)); a = to) { n++; if (str_eq(next, ref)) break; snprintf(at, sizeof at, "%s", next); }
    return n;
}
void jmap_run_mails(Acc *a, Post *p) {
    if (!a) return;
    if (p->flag) go_by_name();
    struct { const char *jid; int id; } memo[8] = {0}; // most letters lie in the same few mailboxes
    int slot = 0;
    for (int i = 0; i < p->mails.n; i++) {
        Mail *m = &p->mails.v[i];
        char ref[16];
        const u64 by = came_by(m);
        if (m->full) { pthread_mutex_lock(&a->mu); jmap_set_del(&a->came_in, m->jid); pthread_mutex_unlock(&a->mu); } // from here on the letter says it itself
        for (int k = 0; by && k < a->shadows.n; k++) if (a->shadows.v[k].type == OP_BRING && a->shadows.v[k].key == by) {
            char name[16];
            snprintf(name, sizeof name, "#%d", a->shadows.v[k].temp);
            char *is = jmap_ref_find(a, name);
            if (!is) jmap_ref_set(a, name, m->jid); // a power cut has taken that, and the mark says it for certain
            named_as(a, name, m->jid, false);
            const Email *e = model_find(a->id, name); // it stands there as the old account knows it. But it has gone on, or is to be deleted: an order says so, and calls it by its own name
            bool goes_on = false;
            for (int x = 0; e && x < a->shadows.n; x++) goes_on |= a->shadows.v[x].type == OP_DESTROY && jmap_set_has(&a->shadows.v[x].ids, m->jid);
            if (goes_on) model_email_gone(a->id, name);
            free(is);
            a->shadows.v[k].came = true;
        }
        Acc *there = goes_to(a->id, m->jid, ref), *in = a;
        const Shadow *goes_so = there ? bringing(there, ref) : NULL;
        if (m->full && !goes_so && arriving(a, m, p->flag)) continue;
        const bool other = p->flag && (goes_so || waits_for(a, m)); // read from the disk
        if (other) tally(a, m, -1);
        if (!waiting_ops(a, &p->arena, m)) { // it is to go. It may stand there by the word of the account it came from, which could not know that
            if (p->flag && model_find(a->id, m->jid)) model_email_gone(a->id, m->jid);
            continue;
        }
        if (goes_so) { // into another account: it is shown there, and if that was ordered by an earlier run it is not yet
            // Brought by way of more than one account it may stand there already, as the first of them knew it. What was done to it in the last one is only known here
            const bool stands = model_find(there->id, ref);
            const int way = steps_to(a, m->jid, ref);
            if (!m->full || (stands && !(p->flag && way < goes_so->way))) continue;
            bringing(there, ref)->way = way;
            char *is = jmap_ref_find(there, ref);
            const char *const was = m->jid;
            // It has arrived, and the run ended before the old one was to go: it stands there by its own name, or has gone on from there
            char **boxes = m->boxes;
            const int n_boxes = m->n_boxes;
            m->boxes = goes_so->add.v, m->n_boxes = goes_so->add.n;
            bool stays = !is || !(model_find(there->id, is) || mail_kept_here(there, is) || jmap_ref_marked(there, "ended", ref));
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
                overlay(&m->kw, &m->n_kw, &p->arena, &step->words, &step->remove);
                stays = waiting_ops(next, &p->arena, m);
                char *own = jmap_ref_find(next, name), *as = m->jid; // orders that call it by its own name already
                if (own && stays) m->jid = own, stays = waiting_ops(next, &p->arena, m), m->jid = as;
                free(own);
            }
            if (!stays || !str_eq(m->jid, ref)) continue;
            char *made = jmap_ref_find(there, ref); // it has just been told by which name it is known there, and nothing would give it that any more
            if (made && !stands) m->jid = arena_strndup(&p->arena, made, strlen(made));
            free(made);
            for (int k = 0; k < m->n_boxes; k++) model_box(there->id, m->boxes[k]); // those of that account may come later
            memset(memo, 0, sizeof memo);
        }
        if (other && !(goes_so && model_find(in->id, m->jid))) tally(in, m, 1);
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
            free(e->written), e->written = NULL;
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
    if (copies_late) copies_shown();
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
    char *patch = !day || jmap_answer_meant(arena, event, day, (const i64[4]){0}) ? answer_patch_json(event, day, say, mine, a) : NULL;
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
    static u64 at;
    static bool any;
    if (at == shadows_now) return any;
    at = shadows_now, any = false;
    for (int i = 0; i < accs.n; i++) for (int k = 0; k < accs.v[i]->shadows.n; k++) any |= accs.v[i]->shadows.v[k].from != 0;
    return any;
}
// Which of the orders on their way are about something in this list: with an address book on its way there are 20,000, and each page that comes would ask all of them for each of its cards
static int *orders_for(Acc *a, Arena *arena, const char *kind, const Json *list, int *n) {
    Set here = {0};
    for (const Json *o = list->child; o; o = o->next) if (json_str(o, "id") && is_named(a, json_str(o, "id"))) jmap_set_add(&here, json_str(o, "id"));
    int *out = here.n ? arena_alloc(arena, (size_t)(a->shadows.n + 1) * sizeof *out) : NULL;
    *n = 0;
    for (int i = 0; here.n && i < a->shadows.n; i++) {
        const Set *ids = &a->shadows.v[i].ids;
        if (!concerns(&a->shadows.v[i], kind)) continue;
        bool any = false;
        for (u32 k = 0; k < ids->cap && !any; k++) { const char *id = ids->v[k] ? jmap_set_at(ids, k) : NULL; any = id && jmap_set_has(&here, id); }
        if (any) out[(*n)++] = i;
    }
    jmap_set_free(&here);
    return out;
}
typedef struct { u64 id; int i; } About; // the i-th of these orders is about this one
static int about_cmp(const void *x, const void *y) { const About *a = x, *b = y; return a->id != b->id ? (a->id > b->id) - (a->id < b->id) : a->i - b->i; }
static const Json *under_ops(Acc *a, Arena *arena, int type, const Json *list) {
    const char *kind = kind_of(type);
    const bool moves = anything_moves();
    bool any = moves;
    for (int i = 0; i < a->shadows.n && !any; i++) any = concerns(&a->shadows.v[i], kind);
    if (!any || !list || list->type != J_ARR) return list;
    int n = 0;
    const int *of = orders_for(a, arena, kind, list, &n);
    Vec(About) about = {0}; // by id, and then as they were given: thousands of people may come, and an order wait for each of them
    for (int i = 0; i < n; i++) { const Set *ids = &a->shadows.v[of[i]].ids; for (u32 k = 0; k < ids->cap; k++) if (ids->v[k] && jmap_set_at(ids, k)) vec_push(&about, ((About){hash_str(jmap_set_at(ids, k)), i})); }
    if (about.n) qsort(about.v, (size_t)about.n, sizeof *about.v, about_cmp);
    Json *out = arena_alloc(arena, sizeof *out), **tail = &out->child;
    out->type = J_ARR;
    for (const Json *o = list->child; o; o = o->next) {
        const char *id = json_str(o, "id");
        const Json *now = moves && moving_away(a, kind, id) ? NULL : o;
        const u64 its = id ? hash_str(id) : 0;
        int at = 0;
        for (int hi = id ? about.n : 0; at < hi;) { const int mid = (at + hi) / 2; if (about.v[mid].id < its) at = mid + 1; else hi = mid; }
        for (; id && now && at < about.n && about.v[at].id == its; at++) {
            const Shadow *s = &a->shadows.v[of[about.v[at].i]];
            if (!jmap_set_has(&s->ids, id)) continue;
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
    vec_free(&about);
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
static void coming_look(void);
static void left_note(const Acc *a, ShareKind kind, const char *jid);
// The server has made somebody, or an event, and his order does not know that yet: the answer was lost, or the run ended before it. What we made ourselves is shown already, or will be in a
// moment, with all that has been done to it since. So what comes stays back until the order is over (shown_again); else he would stand here twice meanwhile, and be counted twice
static void uid_seen(Acc *a, const char *uid, const char *id);
static bool same_calendar(Arena *arena, const Json *o, const char *json) { // an event from a file or an invitation has brought its uid: its original may lie in another calendar
    const Json *in = json_get(json_parse(arena, json, strlen(json)), "calendarIds");
    for (const Json *c = in ? in->child : NULL; c; c = c->next) if (json_bool(json_get(o, "calendarIds"), c->key, false)) return true;
    return false;
}
static const Json *held_back(Acc *a, Arena *arena, int type, const Json *list) {
    if ((type != T_EVENT && type != T_CONTACT) || !list || list->type != J_ARR) return list;
    Set uids = {0};
    for (int i = 0; i < a->shadows.n; i++) {
        Shadow *s = &a->shadows.v[i];
        if (s->type != OP_PUT || !s->uid_made || !concerns(s, kind_of(type))) continue;
        if (!uids.cap) for (const Json *o = list->child; o; o = o->next) if (json_str(o, "id") && json_str(o, "uid") && *json_str(o, "id") != '#') jmap_map_put(&uids, json_str(o, "uid"), json_str(o, "id"));
        if (!uids.n) break;
        if (!jmap_map_get(&uids, s->uid_made)) continue;
        Json *o = list->child; // several may have it, and only one of them is what this order has made
        for (; o; o = o->next) {
            const char *id = json_str(o, "id");
            if (!id || *id == '#' || !str_eq(json_str(o, "uid"), s->uid_made) || (s->hid && !str_eq(s->hid, id)) || jmap_strs_has(&s->before, id)) continue;
            if (type != T_EVENT || s->fresh || same_calendar(arena, o, s->json)) break;
        }
        if (!o) continue; // or it stays back for the order before this one: made, taken back and made again under the same uid. When that one is over it comes once more, and then stays back for this
        set_text(&s->hid, json_str(o, "id"));
        *o = (Json){.type = J_NULL, .next = o->next};
    }
    jmap_set_free(&uids);
    return list;
}
static void uid_seen(Acc *a, const char *uid, const char *id) {
    const char *was = jmap_map_get(&a->uid_of, uid);
    if (was && *was != '#' && *id != '#' && !str_eq(was, id)) {
        const char *more = jmap_map_get(&a->uid_more, uid);
        Buf b = {0};
        buf_fmt(&b, "%s%s%s", more ? more : "", more ? " " : "", was);
        for (const char *s = more; s && *s; s += strcspn(s, " "), s += *s == ' ') if (strcspn(s, " ") == strlen(was) && !strncmp(s, was, strlen(was))) b.n = 0;
        if (b.n) jmap_map_put(&a->uid_more, uid, b.p);
        buf_free(&b);
    }
    jmap_map_put(&a->uid_of, uid, id);
}
static Strs uid_ids(Acc *a, const char *key) { // all that have been seen under this uid, the last one first
    Strs all = {0};
    const char *now = jmap_map_get(&a->uid_of, key), *more = now ? jmap_map_get(&a->uid_more, key) : NULL;
    if (now && *now != '#') jmap_strs_add(&all, now);
    char *rest = more ? xstrdup(more) : NULL;
    for (char *save, *id = rest ? strtok_r(rest, " ", &save) : NULL; id; id = strtok_r(NULL, " ", &save)) if (*id != '#') jmap_strs_add(&all, id);
    free(rest);
    return all;
}
// Who has the uid already of somebody who is to be made: he is another one, whatever becomes of the order. Somebody who was deleted comes back beside the second one who bears his uid, and an
// answer that was lost does not make the two one. Not so an event: there the same uid in the same calendar, or one that was invented here, is the same event (674), and that is looked at where it
// is made (same_place). But one that moves here is made anew: both may have been invited to the same meeting, and that which was here is not the one that moves
static void others_noted(Acc *a, Rec *r) {
    const Op *o = r->op;
    const bool person = str_eq(o->kind, "ContactCard");
    char *uid = o->type == OP_PUT && !o->n && o->json && (person || (o->from && str_eq(o->kind, "CalendarEvent"))) ? jmap_uid_in(o->json) : NULL;
    if (!uid) return;
    Buf key = {0};
    buf_fmt(&key, "%s%s", person ? "" : "\1", uid);
    Strs all = uid_ids(a, key.p);
    for (int i = 0; i < all.n; i++) {
        char *is = engine_object(a->id, o->kind, all.v[i]);
        if (is || moving_away(a, o->kind, all.v[i])) jmap_strs_add(&r->before, all.v[i]); // the latter lies here still, and only the other account says so: taken for the one that is made here it would be deleted with that move, and then it is in neither
        free(is);
    }
    jmap_strs_free(&all), buf_free(&key), free(uid);
}
static void event_drop(Acc *a, const char *jid, const char *const *keep, int n);
static void twins_back(Acc *a) { // orders that came to an account which is shown already
    for (int i = 0; i < a->shadows.n; i++) {
        Shadow *s = &a->shadows.v[i];
        if (!s->late || !s->uid_made || s->hid) continue;
        const bool person = str_eq(s->kind, "ContactCard");
        Buf key = {0};
        buf_fmt(&key, "%s%s", person ? "" : "\1", s->uid_made);
        Strs all = uid_ids(a, key.p);
        for (int k = 0; k < all.n && !s->hid; k++) { // several may have it, and only one of them is what this order has made
            const char *id = all.v[k];
            char *is = jmap_strs_has(&s->before, id) ? NULL : engine_object(a->id, s->kind, id);
            Arena arena = {0};
            const Json *o = is ? json_parse(&arena, is, strlen(is)) : NULL;
            if (o && (person || s->fresh || same_calendar(&arena, o, s->json))) {
                set_text(&s->hid, id);
                if (person) model_contact_gone(a->id, id); else event_drop(a, id, NULL, 0), model_event_gone(a->id, id); // its changed days too: no one else takes them out when the order is called off
            }
            arena_free(&arena), free(is);
        }
        jmap_strs_free(&all), buf_free(&key);
    }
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
static void exception_here(Acc *a, const char *xid) {
    for (int k = 0; k < a->exceptions.n; k++) if (str_eq(a->exceptions.v[k], xid)) return;
    jmap_strs_add(&a->exceptions, xid);
}
static void take_events(Acc *a, const Json *list, Arena *arena) {
    for (const Json *l = list->child; l; l = l->next) {
        const Json *j = jmap_days_mine(arena, l, mine, a);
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
        if (json_str(j, "uid")) uid_seen(a, arena_printf(arena, "\1%s", json_str(j, "uid")), id);
        for (int i = 0; i < n; i++) {
            char *xid = arena_printf(arena, "%s/%s", id, when[i]);
            CalEvent *o = model_event(a->id, xid);
            o->calendar = calendar;
            if (!jmap_event_from_json(x[i], o, mine, a)) { model_event_gone(a->id, xid); continue; }
            o->recurrence = jmap_event_occurrence(j, when[i]);
            exception_here(a, xid);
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
static void photo_set(Acc *a, Contact *c, const char *src, Image *im) { // takes im
    if (c->photo) image_free(c->photo);
    c->photo = im;
    if (im) jmap_map_put(&a->shown, c->jid, src); else jmap_set_del(&a->shown, c->jid);
    if (im) free(im->kept), im->kept = jmap_photo_name(a, src), im->of = c->id;
}
bool engine_photo(const void *image, Buf *out) {
    const char *name = ((const Image *)image)->kept;
    const char *second = name ? strchr(name, '\n') : NULL; // see jmap_photo_name
    char first[300];
    if (!second) return false;
    snprintf(first, sizeof first, "%.*s", (int)(second - name), name);
    if (!jmap_cache_get(first, out) && !jmap_cache_get(second + 1, out)) return false;
    if (out->n && out->n <= 4 << 20 && picture_type(out->p, out->n)) return true;
    buf_free(out);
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
        uid_seen(a, uid ? uid : id, id);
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
    if (a && p->json) p->json = under_ops(a, &p->arena, p->kind, held_back(a, &p->arena, p->kind, p->json));
    if (a && p->json) switch (p->kind) {
    case T_BOX: take_boxes(a, p->json); break;
    case T_IDENTITY: take_identities(a, p->json); break;
    case T_QUOTA: take_quota(a, p->json); break;
    case T_CALENDAR:
        for (const Json *j = p->json->child; j; j = j->next) if (json_str(j, "id")) {
            Calendar *c = model_calendar(a->id, json_str(j, "id"));
            jmap_calendar_from_json(j, c);
            c->shared &= !a->parent; // who else sees what is theirs is no sign of ours
        }
        model_changed(CH_CALENDAR);
        break;
    case T_EVENT: take_events(a, p->json, &p->arena); break;
    case T_BOOK:
        for (const Json *j = p->json->child; j; j = j->next) if (json_str(j, "id")) {
            AddressBook *b = model_book(a->id, json_str(j, "id"));
            jmap_book_from_json(j, b);
            b->shared &= !a->parent;
        }
        model_changed(CH_CONTACTS);
        break;
    case T_CONTACT: take_contacts(a, p); break;
    default: break;
    }
    if (a && p->json && (p->kind == T_BOX || p->kind == T_CALENDAR || p->kind == T_BOOK)) coming_look();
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
    free(e->written), e->written = xstrdup(d->mark ? d->mark : "");
    e->flags = F_DRAFT | F_SEEN;
    for (int i = 0; i < e->files.n; i++) { Attachment *f = &e->files.v[i]; free(f->part); free(f->blob); free(f->name); free(f->type); free(f->cid); free(f->mark); }
    e->files.n = 0;
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        Buf part = {0}, blob = {0};
        jmap_kept_name(a, r, i, key);
        buf_fmt(&part, "%d", i + 2);
        buf_str(&blob, f->blob ? f->blob : KEPT_BLOB);
        if (!f->blob) buf_str(&blob, key);
        vec_push(&e->files, ((Attachment){.part = part.p, .blob = blob.p, .name = f->name, .type = f->type, .cid = f->cid, .size = f->size, .inline_ = f->cid != NULL, .mark = f->mark}));
        if (!f->cid) e->flags |= F_ATTACH;
        f->name = f->type = f->cid = f->mark = NULL;
        e->size += f->size;
    }
    e->boxes.n = 0;
    vec_push(&e->boxes, in->id);
    model_email_ready(e, false);
    model_changed(CH_EMAILS | CH_BODY);
    jmap_rec_free(r);
}
static void show_made(Acc *a, Shadow *s, int type) {
    Post p = {.kind = type};
    const Json *o = waiting_object(&p.arena, s);
    s->late = false;
    // Killed between the answer and the end of its order: then it has its name, and what was ordered for it afterwards says that one. It counts for what stands here under "#17" as well
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", s->temp);
    char *is = o ? jmap_ref_find(a, ref) : NULL;
    for (int i = 0; is && i < a->shadows.n; i++) if (jmap_set_has(&a->shadows.v[i].ids, is)) jmap_set_add(&a->shadows.v[i].ids, ref), shadows_now++, named_now++;
    free(is);
    if (o) {
        Json list = {.type = J_ARR, .child = (Json *)o, .len = 1};
        p.json = &list;
        jmap_run_objects(a, &p);
    }
    arena_free(&p.arena);
}
static const int MADE_ORDER[] = {T_CALENDAR, T_EVENT, T_CONTACT}; // an event may lie in a new calendar
static void show_waiting(Acc *a);
static void show_more(void *account) { Acc *a = acc_of((int)(intptr_t)account); if (a) a->showing = 0; if (a && a->loaded) show_waiting(a); }
static void show_waiting(Acc *a) { // what an earlier run made here, and the server does not know yet. An address book that was on its way may be 20,000 people: a little at a time
    const double until = now_s() + 0.012;
    if (a->showing) return;
    for (int i = 0; i < a->shadows.n; i++) if (a->shadows.v[i].late && a->shadows.v[i].type == OP_DRAFT) show_draft(a, &a->shadows.v[i]);
    for (int k = 0; k < COUNT(MADE_ORDER); k++)
        for (int i = 0; i < a->shadows.n; i++) {
            if (!a->shadows.v[i].late || !concerns(&a->shadows.v[i], kind_of(MADE_ORDER[k]))) continue;
            if (now_s() > until) { a->showing = loop_timer(0.002, show_more, (void *)(intptr_t)a->id); return; }
            show_made(a, &a->shadows.v[i], MADE_ORDER[k]);
        }
}
static void show_now(Acc *a, int temp) { // the server has made it, and it is not even here yet
    for (int i = 0; a->showing && i < a->shadows.n; i++)
        for (int k = 0; k < COUNT(MADE_ORDER); k++) if (a->shadows.v[i].late && a->shadows.v[i].temp == temp && concerns(&a->shadows.v[i], kind_of(MADE_ORDER[k]))) show_made(a, &a->shadows.v[i], MADE_ORDER[k]);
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
        case T_BOX: left_note(a, SHARE_BOX, id); model_box_gone(a->id, id); break;
        case T_EMAIL: model_email_gone(a->id, id); break;
        case T_EVENT: event_drop(a, id, NULL, 0); model_event_gone(a->id, id); break;
        case T_CONTACT: model_contact_gone(a->id, id); jmap_set_del(&a->photos, id); jmap_set_del(&a->shown, id); break;
        case T_CALENDAR: left_note(a, SHARE_CALENDAR, id); model_calendar_gone(a->id, id); break;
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
    free(s->mid); free(s->subject); free(s->hid); free(s->uid_made);
    jmap_strs_free(&s->before); jmap_strs_free(&s->words); jmap_strs_free(&s->brings);
}
static void shown_again(Acc *a, Shadow *s) {
    if (!s->hid) return;
    Buf b = {0};
    buf_fmt(&b, "%c%s", s->type == OP_BRING ? 'M' : str_eq(s->kind, "ContactCard") ? 'K' : 'V', s->hid);
    pthread_mutex_lock(&a->mu);
    vec_push(&a->again, b.p);
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
}
static int shadow_at(const Acc *a, u64 uid) { // they stand as they were ordered, nearly always; -1: it is not there. When an address book is taken back 40,000 are done within a moment
    int lo = 0, hi = a->shadows.n;
    while (lo < hi) { const int mid = (lo + hi) / 2; if (a->shadows.v[mid].uid < uid) lo = mid + 1; else hi = mid; }
    if (lo < a->shadows.n && a->shadows.v[lo].uid == uid) return a->shadows.v[lo].type == SHADOW_OVER ? -1 : lo;
    for (int i = 0; i < a->shadows.n; i++) if (a->shadows.v[i].uid == uid && a->shadows.v[i].type != SHADOW_OVER) return i;
    return -1;
}
void jmap_run_op_done(Acc *a, Post *p) {
    bool letters = false;
    const int i = a ? shadow_at(a, p->uid) : -1;
    if (i >= 0) { letters = a->shadows.v[i].type <= OP_DESTROY || a->shadows.v[i].type == OP_BRING; shown_again(a, &a->shadows.v[i]); bring_off(&a->shadows.v[i]); shadow_over(a, i); }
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
static const Rec *telling;
static bool told_now; // meanwhile: it is asked for once more after that
static void untold_over(Acc *a, const u64 *but, int n);
typedef struct { int account; u64 uid; char *why; } Waiting;
static void failed_later(void *user) {
    Waiting *w = user;
    Acc *a = acc_of(w->account);
    if (a) {
        Post *p = jmap_post_new(a, jmap_run_op_failed);
        p->uid = w->uid, p->a = arena_strndup(&p->arena, w->why, strlen(w->why));
        jmap_post_send(p);
    }
    free(w->why); free(w);
}
static bool store_read(Acc *a) {
    pthread_mutex_lock(&a->mu);
    const bool read = a->store != NULL || a->worker_done;
    pthread_mutex_unlock(&a->mu);
    return read || !jmap_key_known();
}
static bool back_ordered(const Acc *a, const Op *made) { // is its Undo on the way? See engine_move_back
    const int by = made->type == OP_BRING ? OP_DESTROY : made->type == OP_PUT ? OP_DEL : -1;
    for (int i = 0; i < a->shadows.n && made->temp > 0; i++) if (a->shadows.v[i].type == by && a->shadows.v[i].temp == made->temp && str_eq(a->shadows.v[i].kind, made->kind)) return true;
    return false;
}
void jmap_run_op_failed(Acc *a, Post *p) {
    jmap_run_op_done(a, p);
    if (!a) return;
    Rec *r = NULL;
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->refused.n && !r; i++) if (a->refused.v[i]->uid == p->uid) { r = a->refused.v[i]; if (!r->tried && back_ordered(a, r->op)) r = NULL; else vec_del(&a->refused, i); break; }
    pthread_mutex_unlock(&a->mu);
    if (!r) return; // told already, or he has taken it back meanwhile: the worker ends both (never_heard)
    const Op *o = r->op;
    Acc *old = o->from ? acc_of(o->from) : NULL;
    if (old && o->type == OP_BRING && r->late && !store_read(old)) { // it is asked below what lies there, and nobody knows yet
        pthread_mutex_lock(&a->mu);
        vec_push(&a->refused, r);
        pthread_mutex_unlock(&a->mu);
        Waiting *w = xcalloc(1, sizeof *w);
        *w = (Waiting){a->id, r->uid, xstrdup(p->a)};
        loop_timer(.05, failed_later, w);
        return;
    }
    char *is = old && o->type == OP_BRING ? jmap_ref_find(old, o->from_jid) : NULL; // it was only on its way there itself
    if (is) free(r->op->from_jid), r->op->from_jid = is;
    bool comes = false; // it has come there, and is not in our own store yet
    for (int i = 0; is && i < old->shadows.n; i++) { char ref[16]; snprintf(ref, sizeof ref, "#%d", old->shadows.v[i].temp); char *its = old->shadows.v[i].type == OP_BRING ? jmap_ref_find(old, ref) : NULL; comes |= str_eq(its, is); free(its); }
    if (is && !comes && !mail_here(old, is)) set_text(&r->op->from_jid, "#"); // and by now it is nowhere
    // Opening a letter marks it as read, and nobody has asked for that: where it may not be, it is taken back quietly (442)
    bool seen = a->parent && o->type == OP_KEYWORDS && o->quiet;
    const bool heard = seen || !r->refusal;
    if (!heard) vec_push(&a->untold, r);
    telling = r; // whatever is said, or not worth a word: this order is needed to the end of this
    if (!seen) model_op_failed(o, p->a);
    if (o->type == OP_BRING) jmap_leaving_end(a->id, r->key); // it is over, whoever has heard of it
    if (old) {
        Buf b = {0};
        buf_fmt(&b, "%c%s", o->type == OP_BRING ? 'M' : str_eq(o->kind, "ContactCard") ? 'K' : 'V', o->from_jid);
        pthread_mutex_lock(&old->mu); // there it still is: shown again
        vec_push(&old->again, b.p);
        pthread_cond_signal(&old->wake);
        pthread_mutex_unlock(&old->mu);
    }
    if (heard) jmap_rec_forget(a, r), jmap_rec_free(r);
    telling = NULL;
    if (told_now) told_now = false, model_heard(a->id);
}
static void untold_over(Acc *a, const u64 *but, int n) {
    for (int i = a->untold.n; i-- > 0;) {
        Rec *r = a->untold.v[i];
        bool stays = false;
        for (int k = 0; k < n; k++) stays |= but[k] == r->uid;
        if (stays) continue;
        vec_del(&a->untold, i);
        jmap_rec_forget(a, r), jmap_rec_free(r);
    }
}
void engine_told(int account, const u64 *but, int n) { Acc *a = engine_is_demo() ? NULL : acc_of(account); if (a && telling) told_now = true; else if (a) untold_over(a, but, n); }
u64 engine_telling(void) { return telling ? telling->uid : 0; }
void jmap_sent_key(int account, int temp, char out[60]) { snprintf(out, 60, "op-sent/%d/%d", account, temp); }
void jmap_doubt_key(int account, int temp, char out[60]) { snprintf(out, 60, "op-doubt/%d/%d", account, temp); }
void jmap_left_key(int account, int temp, char out[60]) { snprintf(out, 60, "op-left/%d/%d", account, temp); }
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
    jmap_left_key(account, temp, key);
    if (local) jmap_db_del(local, key);
}
bool engine_back_has(const char *letter, int rev, int file) { char key[80]; kept_back_name(letter, rev, file, key); return jmap_kept_has(key); }
bool engine_back_put(const char *blob, const void *p, size_t n) { 
    const char *sha = strstr(blob, "/0/s");
    char is[44];
    kept_sha(p, n, is);
    return (!sha || str_eq(sha + 4, is)) && jmap_kept_put(blob + strlen(KEPT_BLOB), p, n) && jmap_kept_sure(); // never under the name of another
} // its name as well
// Which sealed copies there are of a letter's files, whatever version they were made for: "since rev/file rev/file ...", written down before they are made. Each file knows
// by OutFile.kept which one has its bytes, and so an older one stays until a newer one is certain (573, 580). What an end in the wrong moment leaves goes when nobody
// has asked for the letter for 60 days (notes_over)
typedef struct { int rev, file; char of[48]; } Copy; // of: "x" and the mark of a file that lay in a draft only, or "s" and the SHA-256 of one that lies beside an open letter, with rev and file 0; else ""
typedef Vec(Copy) Copies;
static bool same_copy(const Copy *a, const Copy *b) { return a->rev == b->rev && a->file == b->file && !strcmp(a->of, b->of); }
static bool copy_read(const char *s, Copy *c, int *n) { // "3/1" or "0/x..."
    *c = (Copy){0}, *n = 0;
    if (sscanf(s, " 0/%44[xs0-9A-Za-z_-]%n", c->of, n) == 1 && strlen(c->of) == (*c->of == 'x' ? 1 + FILE_MARK : *c->of == 's' ? 44 : 0)) return true;
    *c = (Copy){0};
    return sscanf(s, "%d/%d%n", &c->rev, &c->file, n) == 2;
}
static void copy_word(const Copy *c, char out[60]) { if (*c->of) snprintf(out, 60, "0/%s", c->of); else snprintf(out, 60, "%d/%d", c->rev, c->file); }
static void copy_name(const char *letter, const Copy *c, char out[80]) { char word[60]; copy_word(c, word); snprintf(out, 80, KEPT_BACK "%.16s/%.50s", letter, word); }
// Letters whose copy is on this disk, with everything up to that rev: only then may what the server has of them go (jmap_letter_kept). One that is over is written down, for a
// later run: nobody has it any more, or it was sent, and what was ordered for it is still to be done
typedef struct { char letter[17]; int rev; } HereNow;
static Vec(HereNow) here_now;
static pthread_mutex_t here_lock = PTHREAD_MUTEX_INITIALIZER;
void engine_letter_kept(const char *letter, int rev) {
    char key[40];
    int i = 0;
    pthread_mutex_lock(&here_lock);
    while (i < here_now.n && !str_eq(here_now.v[i].letter, letter)) i++;
    if (i == here_now.n) { HereNow x = {.rev = 0}; snprintf(x.letter, sizeof x.letter, "%s", letter); vec_push(&here_now, x); }
    here_now.v[i].rev = MAX(here_now.v[i].rev, rev);
    pthread_mutex_unlock(&here_lock);
    snprintf(key, sizeof key, "op-over/%.16s", letter);
    char now[24];
    snprintf(now, sizeof now, "%lld", (long long)time(NULL));
    if (rev == INT_MAX) engine_save_blob(key, now); // for 60 days, as the others (notes_over)
}
void engine_letter_open(const char *letter) { // it was over, and lies open again
    char key[40];
    if (jmap_letter_kept(letter) != INT_MAX) return;
    pthread_mutex_lock(&here_lock);
    for (int i = 0; i < here_now.n; i++) if (str_eq(here_now.v[i].letter, letter)) here_now.v[i].rev = 0;
    pthread_mutex_unlock(&here_lock);
    snprintf(key, sizeof key, "op-over/%.16s", letter);
    engine_save_blob(key, NULL);
}
int jmap_letter_kept(const char *letter) { // the rev; INT_MAX: it is over; 0: nobody has said it in this run
    char key[40];
    int rev = 0;
    Buf b = {0};
    pthread_mutex_lock(&here_lock);
    for (int i = 0; i < here_now.n; i++) if (str_eq(here_now.v[i].letter, letter)) rev = here_now.v[i].rev;
    pthread_mutex_unlock(&here_lock);
    snprintf(key, sizeof key, "op-over/%.16s", letter);
    if (!rev && jmap_db_get(jmap_ops_db(), key, &b)) rev = INT_MAX;
    buf_free(&b);
    return rev;
}
void engine_back_name(const char *letter, const char *mark, char out[80]) {
    Copy c = {0};
    snprintf(c.of, sizeof c.of, "x%s", mark);
    copy_name(letter, &c, out);
}
bool engine_back_there(const char *kept) { return kept && str_starts(kept, KEPT_BLOB KEPT_BACK) && jmap_kept_has(kept + strlen(KEPT_BLOB)); }
static void copies_add(Copies *all, Copy c) {
    for (int i = 0; i < all->n; i++) if (same_copy(&all->v[i], &c)) return;
    vec_push(all, c);
}
static void copies_read(const char *s, Copies *all) {
    Copy c;
    int n;
    for (s = s ? strchr(s, ' ') : NULL; s && copy_read(s, &c, &n); s += n) copies_add(all, c);
}
static void copies_of(const char *letter, char key[40], Copies *all) {
    snprintf(key, 40, "op-back/%.16s", letter);
    char *s = *letter ? engine_load_blob(key) : NULL;
    copies_read(s, all);
    free(s);
}
static void copy_gone(const char *letter, Copy c) { char key[80]; copy_name(letter, &c, key), jmap_finished_drop(key), jmap_kept_del(key); }
void engine_back_gone(const char *letter, int rev, int files) { // the list stays: a worker may be writing one just now
    char key[40];
    Copies all = {0};
    copies_of(letter, key, &all);
    for (int i = 0; i < files; i++) copies_add(&all, (Copy){.rev = rev, .file = i});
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
        int n;
        for (int k = 0; k < 2; k++) if (names[k] && !strncmp(names[k], ours, (size_t)len) && copy_read(names[k] + len, &c, &n)) copies_add(&stay, c);
    }
    // An earlier one goes only when nothing waits for the disk, and never one of the version before: what lies there may still be of that time
    const bool certain = sent && had && mail_kept();
    const int named = stay.n;
    int last = 0;
    for (int i = 0; i < had; i++) last = MAX(last, all.v[i].rev);
    for (int i = 0; i < had; i++) {
        bool stays = !certain || all.v[i].rev == last;
        for (int k = 0; k < named; k++) stays |= same_copy(&stay.v[k], &all.v[i]);
        if (stays) copies_add(&stay, all.v[i]); else copy_gone(d->letter, all.v[i]);
    }
    for (int i = 0; sent && i < d->files.n; i++) copies_add(&stay, (Copy){.rev = d->rev, .file = i});
    Buf b = {0};
    buf_fmt(&b, "%lld", (long long)time(NULL));
    for (int i = 0; i < stay.n; i++) { char word[60]; copy_word(&stay.v[i], word); buf_fmt(&b, " %s", word); }
    if (*d->letter && (had || stay.n)) engine_save_blob(key, b.p);
    buf_free(&b);
    vec_free(&all), vec_free(&stay);
}
static void find_copies(const char *key, const char *v, size_t n, void *user) {
    char *s = xstrndup(v, n), name[80];
    Copies all = {0};
    copies_read(s, &all);
    for (int i = 0; i < all.n; i++) copy_name(strrchr(key, '/') + 1, &all.v[i], name), jmap_strs_add(user, name);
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
static Set went_told; // what the run before had noted of letters that went, and was told at the start of this one. Killed between that note and the end of the order the order is there as well, and finds out the same once more (1305). "told"; "new": a letter of this run has that number, for after a power cut the numbers may be behind, and it has to hear of itself
void jmap_run_sent(Acc *a, Post *p) {
    if (!a) return;
    char key[60];
    jmap_sent_key(a->id, p->num, key);
    if (p->kind == SENT_YES && str_eq(jmap_map_get(&went_told, key), "told")) jmap_set_del(&went_told, key), jmap_db_del(local, key);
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
    named_as(a, ref, p->b, str_eq(p->a, "LetterThere")); // an event too: else old news goes over a change that waits, and Undo finds nothing to undo (1129)
    if (letter) goes_as(a, ref, p->b, str_eq(p->a, "LetterThere"));
    else if (*p->a) leaves_as(a, ref, p->b);
    if (*p->a) show_now(a, p->num), model_put_made(p->a, p->num, p->b);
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
    size_t n;
    const char *own = sealed_name(r->op->json, &n);
    if (!own) return;
    free(r->message_id);
    r->message_id = xstrndup(own, n);
}
static void note_mail(Rec *r, const Draft *d) {
    const Email *re = d->reply_to_email ? email_get(d->reply_to_email) : NULL, *fw = d->forward_email ? email_get(d->forward_email) : NULL;
    const Email *begun = model_draft_was(d);
    const Email *was = d->draft_email ? email_known(d->draft_email) : NULL; // out of sight already, when it is sent: its draft has to go all the same, also one that another computer wrote (1033)
    u8 rnd[16];
    Buf b = {0};
    random_bytes(rnd, sizeof rnd);
    if (*r->op->own) buf_str(&b, r->op->own); else for (int i = 0; i < 16; i++) buf_fmt(&b, "%02x", rnd[i]);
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
char *jmap_uid_in(const char *json) { // it stands once in them, near the beginning: to read all of each would take long with an address book on its way
    const char *at = strstr(json, "\"uid\":\"");
    if (!at) return NULL;
    size_t n = 0;
    bool plain = true;
    for (at += 7; at[n] && at[n] != '"'; n++) if (at[n] == '\\') plain = false, n += at[n + 1] != 0;
    if (plain) return xstrndup(at, n);
    Arena arena = {0};
    const Json *is = json_parse(&arena, at - 1, n + 2);
    char *out = is && is->type == J_STR ? xstrdup(is->str) : NULL;
    arena_free(&arena);
    return out;
}
static void shadow_add(Acc *a, const Rec *r) {
    const Op *o = r->op;
    Shadow s = {.uid = r->uid, .key = r->key, .type = o->type, .kind = o->kind ? xstrdup(o->kind) : NULL};
    s.counts = o->type != OP_SEND || r->send_at <= time(NULL) + 120;
    s.late = r->late;
    s.temp = o->temp;
    if (o->from) s.from = o->from, s.from_jid = xstrdup(o->from_jid), s.was = o->type == OP_PUT && r->was ? xstrdup(r->was) : NULL;
    s.copy = o->copy, s.shown = !r->late;
    for (int i = 0; o->type == OP_WITHDRAW && i < o->n_remove; i++) if (str_starts(o->remove[i], KEPT_BACK)) { char *name = xstrndup(o->remove[i], strcspn(o->remove[i], "\t")); jmap_strs_add(&s.brings, name); free(name); }
    copies_late |= o->copy && r->late;
    s.off = o->type == OP_BRING && o->back;
    if (s.off) s.from = 0;
    if (o->type == OP_BRING && !o->copy && !s.off) goes(o->from, o->from_jid, a, o->temp);
    if (o->type == OP_BRING) {
        Arena arena = {0};
        const Json *how = json_parse(&arena, o->json, strlen(o->json)), *off = json_get(how, "off"), *on = json_get(how, "on");
        for (const Json *x = on && on->type == J_ARR ? on->child : NULL; x; x = x->next) if (x->type == J_STR) jmap_strs_add(&s.words, x->str);
        s.size = json_int(how, "size", 0), s.date = json_int(how, "date", 0), s.mid = json_str(how, "mid") ? xstrdup(json_str(how, "mid")) : NULL, s.subject = xstrdup(json_str(how, "subject") ? json_str(how, "subject") : "");
        for (const Json *x = off && off->type == J_ARR ? off->child : NULL; x; x = x->next) if (x->type == J_STR) jmap_strs_add(&s.remove, x->str);
        arena_free(&arena);
        jmap_leaving_add(a, r);
        s.tried = r->tried;
        for (int i = 0; r->late && i < r->before.n; i++) jmap_strs_add(&s.before, r->before.v[i]);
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
    if (s.json && o->type == OP_PUT && !o->n && (str_eq(o->kind, "ContactCard") || str_eq(o->kind, "CalendarEvent"))) s.uid_made = jmap_uid_in(s.json), s.fresh = o->fresh;
    for (int i = 0; s.uid_made && i < r->before.n; i++) jmap_strs_add(&s.before, r->before.v[i]);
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
    shadows_now++, named_now++;
    if (o->type == OP_PUT && str_eq(o->kind, "CalendarEvent") && o->n && o->json && strstr(o->json, "recurrenceOverrides")) { // the model shows these days from now on: they go with the event, also when it is gone before the order is carried out (53012)
        Arena arena = {0};
        const Json *j = json_parse(&arena, o->json, strlen(o->json));
        for (const Json *p = j ? j->child : NULL; p; p = p->next) {
            const bool all = str_eq(p->key, "recurrenceOverrides"), one = str_starts(p->key, "recurrenceOverrides/") && !strchr(p->key + 20, '/');
            for (const Json *d = all ? p->child : one ? p : NULL; d; d = all ? d->next : NULL) if (d->type == J_OBJ && !json_bool(d, "excluded", false)) exception_here(a, arena_printf(&arena, "%s/%s", o->jids[0], all ? d->key : d->key + 20));
        }
        arena_free(&arena);
    }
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
    snprintf(r->whose, sizeof r->whose, "%s", *r->op->store ? r->op->store : *a->whose_seen ? a->whose_seen : "-");
    if (r->op->from) snprintf(r->from_whose, sizeof r->from_whose, "%s", *r->op->from_store ? r->op->from_store : from && *from->whose_seen ? from->whose_seen : "-");
    if (!a->parent) free(r->by), r->by = xstrdup(a->email);
}
// Which letters these are stands with the order, in one record: our own store may be behind it after a sudden end or on a full disk, and then nobody could say any more that the server still means
// the same ones. The order would not be carried out, though nobody has changed anything
static void letters_known(Acc *a, Rec *r) {
    enum { MOST = 200, NEW = 1000 }; // the record has to stay small. NEW: of those that an import has just made, for nothing else on the disk says what they are
    JW w = {0};
    int n = 0, fresh = 0;
    for (int i = 0; r->op->type <= OP_DESTROY && i < r->op->n; i++) {
        const Email *e = *r->op->jids[i] == '#' ? NULL : model_find(a->id, r->op->jids[i]);
        if (!e && *r->op->jids[i] != '#') { // an import has made it a moment ago, and it is not fetched yet
            pthread_mutex_lock(&a->mu);
            const char *its = fresh < NEW ? jmap_map_get(&a->came_in, r->op->jids[i]) : NULL;
            if (its) { if (!n++) jw_arr(&w); jw_raw(&w, its); fresh++; }
            pthread_mutex_unlock(&a->mu);
        }
        const size_t mark = e && e->written ? strcspn(e->written, "-") : 0; // without the line that it goes on with
        if (!e || n - fresh >= MOST || (e->written ? mark < 16 : (!e->message_id || !*e->message_id) && (!e->size || !e->date))) continue;
        if (!n++) jw_arr(&w);
        jw_obj(&w); jw_kstr(&w, "id", r->op->jids[i]);
        if (e->written) { char own[80]; snprintf(own, sizeof own, "%.*s", (int)MIN(mark, sizeof own - 1), e->written); jw_kstr(&w, "mark", own); jw_end_obj(&w); continue; } // its length, its time and its name are ours so far, and the server has others: compared with those it would be another letter, and its mailbox another one
        if (e->message_id && *e->message_id) jw_kstr(&w, "mid", e->message_id);
        if (e->size && e->date) jw_kint(&w, "size", (i64)e->size), jw_kint(&w, "date", e->date);
        jw_end_obj(&w);
    }
    if (n) jw_end_arr(&w), r->known = w.b.p;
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
    others_noted(a, r);
    letters_known(a, r);
    if (o->type == OP_PUT && o->n == 1 && str_eq(o->kind, "CalendarEvent")) { // before this one counts
        char *id = xstrndup(o->jids[0], strcspn(o->jids[0], "/"));
        r->was = engine_object(a->id, "CalendarEvent", id);
        if (r->was && strlen(r->was) > 256 << 10) free(r->was), r->was = NULL; // the record has to stay small
        free(id);
    }
    if (o->type == OP_PUT && o->from) { // how it lies there now: what somebody else writes into it from here on is news, and goes along before it is deleted (moved_news); and on its way back only what was done here counts
        char *raw = engine_object_goes(o->from, o->kind, o->from_jid);
        r->was = object_small_json(raw);
        if (r->was && strlen(r->was) > 256 << 10) free(r->was), r->was = NULL;
        free(raw);
    }
    shadow_add(a, r);
    if (o->type == OP_FILED) { // under the name it went by: what answers it says that one
        char key[60];
        Buf was = {0};
        jmap_doubt_key(a->id, o->temp, key);
        if (jmap_db_get(local, key, &was) && was.n) free(r->message_id), r->message_id = xstrndup(was.p, was.n);
        buf_free(&was);
    }
    bool files = (o->type == OP_SEND || o->type == OP_FILED) && o->json;
    for (int i = 0; o->draft && i < o->draft->files.n; i++) files |= !o->draft->files.v[i].blob || *o->draft->files.v[i].blob == '#' || jmap_file_only_there(a, &o->draft->files.v[i]);
    jmap_rec_due(r, files || jmap_too_large(r)); // the worker copies them
    return r;
}
static void rec_note(Acc *a, const Rec *r, bool last) { // at once: whatever happens now, it is not lost. last: of those that are noted together
    char now[24];
    snprintf(now, sizeof now, "%llu", (unsigned long long)r->key);
    if (last) jmap_db_put(local, "op-last", now, strlen(now));
    jmap_rec_save(a, r);
}
static void rec_queue(Acc *a, Rec *r) {
    if (r->op->type == OP_SEND) { char key[60]; jmap_sent_key(a->id, r->op->temp, key); jmap_map_put(&went_told, key, "new"); }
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
// A worker may have put a record about something else there, and wait for the server with it: that says nothing about this letter, and on a slow line it would not count as saved for seconds
bool mail_sent_kept(int temp) { jmap_db_hand_on(local); return jmap_finished_there(mail_kept(), temp) && (engine_is_demo() || jmap_db_kept(local)); }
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
        if (!old && !all.v[i].temp && !all.v[i].brought) { char key[80]; snprintf(key, sizeof key, "op-with/%d/%llu", all.v[i].to, (unsigned long long)all.v[i].key); jmap_db_put(local, key, "no", 2); } // that account is gone: whoever waits for this has to hear that it does not come (moved_news)
        if (r) {
            r->op->account = old->id;
            r->uid = ++last_uid;
            r->key = all.v[i].key;
            char *is = !all.v[i].brought && r->op->n && *r->op->jids[0] == '#' ? jmap_ref_find(old, r->op->jids[0]) : NULL; // the old one is known here by its name: under "#17" nobody would see that it is about to go
            if (is) free(r->op->jids[0]), r->op->jids[0] = is;
            shadow_add(old, r);
            pthread_mutex_lock(&old->mu);
            vec_push(&old->incoming, r);
            pthread_cond_signal(&old->wake);
            pthread_mutex_unlock(&old->mu);
        }
        // Nor is a contact or an event on its way any more. That its order is over comes later as well: taken back in between it would be called off here, and deleted there all the same
        for (int k = 0; !all.v[i].brought && k < a->shadows.n; k++) if (a->shadows.v[k].type == OP_PUT && a->shadows.v[k].from && a->shadows.v[k].temp == all.v[i].temp) a->shadows.v[k].from = 0, shadows_now++;
        // From this moment on the old one is hidden because it is to be deleted, and not for going there: its account may find at once that it lies elsewhere now and stays, and says so only once.
        // That the order is over is told by another worker, and may come after that
        int at = 0;
        while (all.v[i].brought && at < a->shadows.n && !(a->shadows.v[at].type == OP_BRING && a->shadows.v[at].key == all.v[i].brought)) at++;
        if (all.v[i].brought && at < a->shadows.n) bring_off(&a->shadows.v[at]);
        if (all.v[i].brought) jmap_leaving_handed(a->id, all.v[i].brought), jmap_leaving_end(a->id, all.v[i].brought);
        free(all.v[i].json);
    }
    vec_free(&all);
}
// The files of what moves: only the old account can read them, so its own threads fetch them
typedef struct { u64 gen, uid; int from; char *blob; int no; } Fetch; // no: by that the answer finds it. One may still be on its way to the window when all of this has ended
static Vec(Fetch *) fetches;
static int fetch_no;
int jmap_fetching(void) { return fetches.n; }
static void fetch_free(Fetch *f) {
    for (int i = 0; i < fetches.n; i++) if (fetches.v[i] == f) { vec_del(&fetches, i); break; }
    free(f->blob);
    free(f);
}
static void fetched(const void *data, size_t n, const char *err, void *user) {
    Fetch *f = NULL;
    for (int i = 0; i < fetches.n && !f; i++) if (fetches.v[i]->no == (int)(intptr_t)user) f = fetches.v[i];
    if (!f) return;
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
        *f = (Fetch){a->gen, p->uid, p->num, xstrdup(p->ids[i]), ++fetch_no};
        vec_push(&fetches, f);
        if (old) jmap_job_blob(old, p->ids[i], p->ids[i + 1], p->ids[i + 2], false, fetched, (void *)(intptr_t)f->no);
        else fetched(NULL, 0, tr("This account is no longer here."), (void *)(intptr_t)f->no);
    }
}
void jmap_run_moved(Acc *a, Post *p) { (void)p; if (a) hand_on(a); }
static bool same_session(const Acc *a, int other) { // is that one reached by the same sign-in at the same server?
    const Acc *b = acc_of(other);
    return b && (a->parent ? a->parent : a->id) == (b->parent ? b->parent : b->id);
}
void jmap_run_no_older(Acc *a, Post *p) { if (a) model_nothing_older(a->id, p->a); }
void jmap_run_late(Acc *a, Post *p) {
    const Email *e = a ? model_find(a->id, p->a) : NULL;
    if (!e) return;
    char text[ERR_TEXT];
    snprintf(text, sizeof text, tr("“%.200s” has changed back: the server may have carried out an earlier change of yours late. Look at it, and change it again if it is wrong."), CLIP(e->subject && *e->subject ? e->subject : tr("(no subject)"), 200));
    model_says(a->id, text);
}
void jmap_run_said(Acc *a, Post *p) { if (a) model_says(a->id, p->a); }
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
    else if (*p->a == '#' && jmap_ref_marked(old, "there", p->a) && !p->x) jmap_bring_say(a->gen, p->uid, BRING_KEEP, NULL);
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
char *engine_by_uid(int account, const char *uid, bool by_now) {
    Acc *a = engine_is_demo() ? NULL : acc_of(account);
    const char *is = a ? jmap_map_get(&a->uid_of, uid) : NULL;
    return is && by_now ? jmap_ref_find(a, is) : is ? xstrdup(is) : NULL;
}
char *engine_named(int account, const char *ref) { Acc *a = engine_is_demo() ? NULL : acc_of(account); return a ? jmap_ref_find(a, ref) : NULL; }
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
    if (!is_named(a, jid) && !anything_moves()) return b.p; // as the server gave it
    Arena arena = {0}; // with what was done here and is still on its way
    Json *o = json_parse(&arena, b.p, b.n), list = {.type = J_ARR, .child = o, .len = 1};
    const Json *now = o ? under_ops(a, &arena, t, &list)->child : NULL;
    buf_free(&b);
    if (now && now->type == J_OBJ) json_write(now, &b);
    arena_free(&arena);
    return b.p;
}
char *engine_object_goes(int account, const char *kind, const char *jid) { // after a start nobody else has the whole of it: made anew out of what is shown it would get another uid, and lose the rest
    Acc *a = engine_is_demo() ? NULL : acc_of(account);
    if (!a || !jid || *jid != '#') return engine_object(account, kind, jid);
    Buf b = {0};
    Arena arena = {0};
    for (int i = 0; i < a->shadows.n; i++) {
        const Shadow *s = &a->shadows.v[i];
        if (s->type != OP_PUT || s->temp != atoi(jid + 1) || !str_eq(s->kind, kind) || !s->json) continue;
        Json list = {.type = J_ARR, .child = (Json *)waiting_object(&arena, s), .len = 1};
        const Json *now = list.child ? under_ops(a, &arena, str_eq(kind, "ContactCard") ? T_CONTACT : T_EVENT, &list)->child : NULL;
        if (now && now->type == J_OBJ) json_write(now, &b);
        break;
    }
    arena_free(&arena);
    return b.p;
}
char *engine_moved_from(int account, const char *kind, const char *jid, int to) {
    const Acc *a = engine_is_demo() ? NULL : acc_of(account);
    for (int i = 0; a && jid && *jid == '#' && i < a->shadows.n; i++) {
        const Shadow *s = &a->shadows.v[i];
        if (s->temp == atoi(jid + 1) && s->type == OP_PUT && s->from == to && s->was && str_eq(s->kind, kind)) return xstrdup(s->was);
    }
    return NULL;
}
char *engine_move_back(int account, const char *kind, const char *jid, int to) {
    Acc *a = engine_is_demo() ? NULL : acc_of(account);
    const bool letter = str_eq(kind, "Email");
    int at = -1;
    for (int i = 0; a && jid && *jid == '#' && i < a->shadows.n; i++) if (a->shadows.v[i].temp == atoi(jid + 1) && a->shadows.v[i].type == (letter ? OP_BRING : OP_PUT) && !a->shadows.v[i].copy && a->shadows.v[i].from == to && (letter || str_eq(a->shadows.v[i].kind, kind))) at = i;
    if (at < 0) return NULL;
    Op *o = op_new(letter ? OP_DESTROY : OP_DEL, account);
    o->kind = letter ? NULL : xstrdup(kind);
    o->temp = atoi(jid + 1); // jids get the server's name as soon as there is one; this says for good what is called off
    for (int i = 0; letter && i < a->shadows.n; i++) { // where it may lie here, should it have got through: it goes out of all of these
        const Shadow *s = &a->shadows.v[i];
        for (int k = 0; (i == at || (s->type == OP_BOXES && jmap_set_has(&s->ids, jid))) && k < s->add.n; k++) op_id(o, &o->remove, &o->n_remove, account, s->add.v[k]);
    }
    const Email *e = letter ? model_find(account, jid) : NULL; // and where the person has put it since: that order may be done by now, and nobody else knows of it
    for (int i = 0; e && i < e->boxes.n; i++) {
        const Mailbox *b = box_get(e->boxes.v[i]);
        bool has = !b;
        for (int k = 0; k < o->n_remove && b; k++) has |= str_eq(o->remove[k], b->jid);
        if (!has) op_id(o, &o->remove, &o->n_remove, account, b->jid);
    }
    char *was = xstrdup(a->shadows.v[at].from_jid);
    o->back = o->quiet = true;
    const Acc *home = acc_of(to);
    if (!letter && home && *home->whose_seen && a->shadows.v[at].json && !strchr(was, '/')) { // what another computer has written into it there meanwhile goes back with it: see moved_over
        Buf where = {0};
        buf_fmt(&where, "%d %s %s", to, home->whose_seen, was);
        char *all = engine_object_goes(account, kind, jid); // with what was done to it here on the way: that is no news
        o->name = where.p, o->json = object_small_json(all ? all : a->shadows.v[at].json);
        free(all);
    }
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
        a->shadows.n--, shadows_now++, named_now++;
        jmap_rec_free(r);
        hand_on(a); // before what comes now
        free(was);
        return NULL;
    }
    Shadow *s = &a->shadows.v[at];
    bring_off(s);
    s->from = 0, s->off = letter;
    // It went on from there before the server had named it, and has its name since. That news came while nobody here was called so, and does not come again: under "#17" it would never hear of a change or a
    // deletion there, and stand here a second time beside the one that the server tells of
    char *is = !letter && *was == '#' && acc_of(to) ? jmap_ref_find(acc_of(to), was) : NULL;
    if (is) free(was), was = is;
    return was;
}
static int wired_at(const Acc *a, int temp) { for (int i = 0; i < a->wired.n; i++) if (a->wired.v[i].temp == temp) return i; return -1; }
static TakenBack too_late(Acc *a, int temp) { // under mu
    enum { SURE = 30 }; // seconds: as long as it may take to call it off
    int i = wired_at(a, temp);
    if (i < 0 && a->prev) { // until this one has taken over, that one knows: also of the letter that it has on the wire just now
        pthread_mutex_lock(&a->prev->mu);
        const TakenBack how = too_late(a->prev, temp);
        const bool there = wired_at(a->prev, temp) >= 0;
        pthread_mutex_unlock(&a->prev->mu);
        return how == TAKEN && there ? TAKEN_NO_LINE : how;
    }
    if (i < 0) return TAKEN;
    // The address may lead to another server by now, which knows nothing of it: that is seen first
    return !a->wired.v[i].at || a->wired.v[i].at < time(NULL) + SURE ? TAKEN_TOO_LATE : a->ses && a->here && !a->prev ? TAKEN : TAKEN_NO_LINE;
}
const char *engine_store(int account) { const Acc *a = acc_of(account); return a ? a->whose_seen : ""; }
bool engine_store_was(int account, const char *mark) {
    Acc *a = acc_of(account);
    if (!a) return false;
    pthread_mutex_lock(&a->mu);
    const bool was = *mark ? !str_eq(mark, a->whose_seen) && strstr(a->whose_were, mark) : *a->whose_were;
    pthread_mutex_unlock(&a->mu);
    return was;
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
static TakenBack taken_before(Acc *old, int temp) { // decided under its lock, against its thread that sends
    pthread_mutex_lock(&old->mu);
    TakenBack how = old->prev ? taken_before(old->prev, temp) : TAKEN;
    if (how == TAKEN && wired_at(old, temp) >= 0) how = too_late(old, temp) == TAKEN_TOO_LATE ? TAKEN_TOO_LATE : TAKEN_NO_LINE; // it is on its way out, and calls nothing off any more
    if (how == TAKEN) vec_push(&old->taken, temp);
    pthread_mutex_unlock(&old->mu);
    return how;
}
TakenBack engine_take_back(int account, int temp) {
    Acc *a = acc_of(account);
    if (!a) return TAKEN;
    pthread_mutex_lock(&a->mu);
    TakenBack how = a->prev ? taken_before(a->prev, temp) : TAKEN;
    if (how == TAKEN) how = too_late(a, temp);
    if (how == TAKEN) vec_push(&a->taken, temp);
    pthread_mutex_unlock(&a->mu);
    return how;
}
bool engine_back_comes(const char *kept) {
    const char *name = kept && str_starts(kept, KEPT_BLOB KEPT_BACK) ? kept + strlen(KEPT_BLOB) : NULL; // this very file: for another one of the letter nobody has to wait, and an order that the server refuses stands there for ever
    for (int i = 0; name && i < accs.n; i++) for (int k = 0; k < accs.v[i]->shadows.n; k++) if (jmap_strs_has(&accs.v[i]->shadows.v[k].brings, name)) return true;
    return false;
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
        for (int k = 0; k < accs.v[i]->shadows.n; k++) n += accs.v[i]->shadows.v[k].type != OP_SEND && accs.v[i]->shadows.v[k].type != OP_DRAFT && accs.v[i]->shadows.v[k].type != SHADOW_OVER;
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
bool engine_key_file(void) { return engine_locked() && jmap_key_file(); }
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
    if (a && blob) jmap_job_blob(a, blob, name, type, false, fn, user);
    else fn(NULL, 0, tr("This letter is gone."), user);
}
void engine_blob_shown(int account, const char *jid, const char *blob, const char *name, const char *type, BlobFn fn, void *user) {
    Acc *a = jid ? lies_at(account, &jid) : acc_of(account);
    if (a && blob) jmap_job_blob(a, blob, name, type, true, fn, user);
    else fn(NULL, 0, tr("This letter is gone."), user);
}
void engine_file_blob(int account, const char *jid, const Draft *d, int file, BlobFn fn, void *user) {
    Acc *a = jid ? lies_at(account, &jid) : acc_of(account);
    if (a && d->files.v[file].blob) jmap_job_file(a, d, file, fn, user);
    else fn(NULL, 0, tr("This letter is gone."), user);
}
// The beginnings of the pictures in the last letters that were read, one after the other
static struct { u64 key; Buf b; } begins[64];
static int begins_at;
static size_t begins_size; // all of them together: never more than a few letters full of pictures need
static void begin_drop(int i) { begins_size -= begins[i].b.n; buf_free(&begins[i].b); begins[i].b = (Buf){0}, begins[i].key = 0; }
static u64 begin_key(int account, const char *blob, size_t n) { return hash_bytes(blob, n, (u64)account + 1 + hash_str(engine_store(account))); }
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
static bool names(const Account *theirs, const Account *home, const char *email) { // what home's server shares with us is called "ana" or "ana@x.ge". The first is ana only where home's own addresses are
    const char *owner = theirs->email;
    const size_t n = strlen(owner);
    if (strchr(owner, '@')) return str_ieq(owner, email);
    if (strncasecmp(owner, email, n) || email[n] != '@') return false;
    const char *at = strrchr(home->email, '@');
    bool there = at && str_ieq(at, email + n);
    for (int i = 0; i < home->identities.n && !there; i++) there = (at = strrchr(home->identities.v[i].email, '@')) && str_ieq(at, email + n);
    return there;
}
void jmap_busy_here(int account, const char *email, i64 from, i64 to, BusyFn fn, void *user) {
    enum { MOST = 2000 };
    Vec(Busy) all = {0};
    bool known = false;
    const Account *asks = account_get(account), *home = asks && asks->parent ? account_get(asks->parent) : asks; // account may be one that is shared with us, too
    for (int i = 0; i < account_count(); i++) {
        const Account *m = account_at(i);
        if (m->parent ? !home || m->parent != home->id || !names(m, home, email) : !belongs(m->id, email)) continue; // never another server's "ana"
        for (int c = 0; c < cal_count(); c++) known |= cal_at(c)->account == m->id;
        if (!known) continue;
        Occurrence *o = xmalloc(MOST * sizeof *o);
        int n = cal_range(from, to, o, MOST);
        for (int k = 0; k < n; k++) {
            const CalEvent *e = event_get(o[k].event);
            const Calendar *c = e ? cal_get(e->calendar) : NULL;
            if (!c || c->account != m->id || !e->busy || e->cancelled || event_says(e, o[k].says) == 2) continue;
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

// Where it lies on the server, if we may share it: our own, or what somebody lets us share on
static bool sharable(ShareKind kind, int id, int *account, const char **jid) {
    const Mailbox *b = kind == SHARE_BOX ? box_get(id) : NULL;
    const Calendar *c = kind == SHARE_CALENDAR ? cal_get(id) : NULL;
    const AddressBook *k = kind == SHARE_BOOK ? book_get(id) : NULL;
    const bool may = b ? b->may_share : c ? c->may_share : k && k->may_share;
    *account = b ? b->account : c ? c->account : k ? k->account : 0;
    *jid = b ? b->jid : c ? c->jid : k ? k->jid : NULL;
    const Account *m = account_get(*account);
    return m && m->can_share && may && *jid && **jid && **jid != '#';
}
bool may_share(ShareKind kind, int id) {
    int account;
    const char *jid;
    return sharable(kind, id, &account, &jid);
}
static void share_job(ShareKind kind, int id, const char *address, const Principal *who, int may, ShareFn fn, void *user) {
    int account;
    const char *jid;
    const bool ok = sharable(kind, id, &account, &jid);
    Acc *a = ok ? acc_of(account) : NULL;
    if (!a) fn(NULL, tr("This cannot be shared."), user);
    else if (account_get(account)->state != ACC_OK) fn(NULL, tr("There is no connection to the server right now."), user);
    else jmap_job_share(a, kind, jid, address, who, may, fn, user);
}
void share_list(ShareKind kind, int id, ShareFn fn, void *user) { share_job(kind, id, NULL, NULL, 0, fn, user); }
void share_find(ShareKind kind, int id, const char *address, ShareFn fn, void *user) { share_job(kind, id, address, NULL, 0, fn, user); }
void share_give(ShareKind kind, int id, const Principal *who, int may, ShareFn fn, void *user) { share_job(kind, id, NULL, who, may, fn, user); }

// What others share with us, or take back. The server says at once that something is different (ShareNotification), and of which mailbox,
// calendar or address book. It is told when it is here to be seen: the account may still have to come. Until it has been told it stands in our
// store, with the names, for by then the mailbox may have gone; and the state of the notes goes to the disk only after that
#define SHARES_BLOB "share-news"
typedef struct { ShareNews n; char *owner, *jid; int no; bool kept, ready, shown; } Word; // no: of its record; kept: as it is now. shown: somebody may have seen it, though not for long enough. ready: the thing is here, and has a name. Until then it waits, for as long as that takes
static Vec(Word) shares;
static int shares_timer;
static int word_no;           // the last one's
static Vec(int) shares_over;  // told, or true no more: they go from the disk a moment later
static Db *local_db(void);
// Each has a record of its own, so that none is ever larger than the store takes, however many there are
static void word_key(char out[40], int no) { snprintf(out, 40, SHARES_BLOB "/%010d", no); }
static void word_free(Word *w) { free(w->owner); free(w->jid); free(w->n.who); free(w->n.who_email); free(w->n.name); }
static void word_over(const Word *w) { if (w->no) vec_push(&shares_over, w->no); }
static void word_drop(int i) { word_over(&shares.v[i]); word_free(&shares.v[i]); vec_del(&shares, i); }
static const char *short_(Arena *a, const char *s) {
    char c[300];
    if (!s || strlen(s) < sizeof c) return s;
    jmap_clip(c, sizeof c, s);
    return arena_strndup(a, c, strlen(c));
}
static void shares_keep(void) { // what is new among them, and what is over
    if (engine_is_demo()) return;
    Db *s = local_db();
    char key[40];
    int n = 0;
    for (int i = 0; i < shares_over.n; i++) word_key(key, shares_over.v[i]), jmap_db_del(s, key);
    n += shares_over.n;
    shares_over.n = 0;
    for (int i = 0; i < shares.n; i++) {
        Word *x = &shares.v[i];
        if (x->kept) continue;
        JW w = {0};
        Arena arena = {0};
        if (!x->no) x->no = ++word_no;
        jw_obj(&w);
        jw_kint(&w, "account", x->n.account); jw_kstr(&w, "owner", x->owner); jw_kstr(&w, "id", x->jid); jw_kint(&w, "kind", x->n.kind); jw_kbool(&w, "gone", x->n.gone); jw_kbool(&w, "ready", x->ready); jw_kbool(&w, "shown", x->shown);
        jw_kstr(&w, "who", short_(&arena, x->n.who)); jw_kstr(&w, "email", short_(&arena, x->n.who_email)); jw_kstr(&w, "name", short_(&arena, x->n.name)); jw_kint(&w, "role", x->n.role); jw_kbool(&w, "unclear", x->n.unclear);
        jw_end_obj(&w);
        word_key(key, x->no);
        jmap_db_put(s, key, w.b.p, w.b.n);
        x->kept = true;
        buf_free(&w.b);
        arena_free(&arena);
        if (!(++n % 200)) jmap_db_commit(s, false);
    }
    if (n) jmap_db_commit(s, false);
}
static int word_find(int account, const char *owner, ShareKind kind, const char *jid) {
    for (int i = 0; i < shares.n; i++) if (shares.v[i].n.account == account && shares.v[i].n.kind == kind && str_eq(shares.v[i].owner, owner) && str_eq(shares.v[i].jid, jid)) return i;
    return -1;
}
static Strs shares_old; // their keys, as the store was opened
static void word_again(const char *key) {
    Buf v = {0};
    if (!jmap_db_get(local_db(), key, &v)) { buf_free(&v); return; }
    Arena arena = {0};
    const Json *x = json_parse(&arena, v.p, v.n);
    const int account = (int)json_int(x, "account", 0), kind = (int)json_int(x, "kind", 0), no = atoi(key + strlen(SHARES_BLOB) + 1);
    const char *owner = json_str(x, "owner"), *jid = json_str(x, "id"), *who = json_str(x, "who"), *email = json_str(x, "email"), *name = json_str(x, "name");
    word_no = MAX(word_no, no);
    if (!acc_of(account) || !owner || !jid || kind < SHARE_BOX || kind > SHARE_BOOK || word_find(account, owner, (ShareKind)kind, jid) >= 0) vec_push(&shares_over, no); // or heard again meanwhile
    else {
        const ShareNews is = {account, (ShareKind)kind, json_bool(x, "gone", false), xstrdup(who ? who : ""), xstrdup(email ? email : ""), name ? xstrdup(name) : NULL, (Role)CLAMP(json_int(x, "role", 0), 0, ROLE_TEMPLATES), no, json_bool(x, "unclear", false), 0, NULL};
        vec_push(&shares, ((Word){is, xstrdup(owner), xstrdup(jid), no, true, json_bool(x, "ready", false), json_bool(x, "shown", false)}));
    }
    arena_free(&arena);
    buf_free(&v);
}
static int by_no(const void *x, const void *y) { const int p = ((const Word *)x)->no, q = ((const Word *)y)->no; return !p != !q ? !p - !q : (p > q) - (p < q); }
static void shares_again(void) { // of an earlier run, once the store is open
    if (engine_is_demo()) return;
    for (int i = 0; i < shares_old.n; i++) word_again(shares_old.v[i]);
    jmap_strs_free(&shares_old);
    if (shares.n) qsort(shares.v, (size_t)shares.n, sizeof *shares.v, by_no), model_changed(CH_ACCOUNTS);
}
static Acc *acc_of_owner(int parent, const char *jid) { for (int i = 0; i < accs.n; i++) if (accs.v[i]->parent == parent && str_eq(accs.v[i]->jid, jid)) return accs.v[i]; return NULL; }
static const char *shared_name(int account, ShareKind kind, const char *jid, Role *role) { // NULL: it is not here
    const Mailbox *b = kind == SHARE_BOX ? box_get(model_box_id(account, jid)) : NULL;
    *role = b ? b->role : ROLE_NONE;
    if (b) return b->name;
    for (int i = 0; i < cal_count() && kind == SHARE_CALENDAR; i++) if (cal_at(i)->account == account && str_eq(cal_at(i)->jid, jid)) return cal_at(i)->name;
    for (int i = 0; i < book_count() && kind == SHARE_BOOK; i++) if (book_at(i)->account == account && str_eq(book_at(i)->jid, jid)) return book_at(i)->name;
    return NULL;
}
// Its account may find out first that it has gone, and the word about that comes a moment later: what it was called is kept for so long
static struct { int up, box; ShareKind kind; char *owner, *jid, *name; Role role; } parted[40]; // up: our account; box: the number that the mailbox had here
static int parted_n;
static void left_note(const Acc *a, ShareKind kind, const char *jid) {
    Role role;
    const char *name = a->parent ? shared_name(a->id, kind, jid, &role) : NULL;
    if (!name || !*name) return;
    typeof(parted[0]) *x = &parted[parted_n++ % COUNT(parted)];
    free(x->owner); free(x->jid); free(x->name);
    *x = (typeof(*x)){a->parent, kind == SHARE_BOX ? model_box_id(a->id, jid) : 0, kind, xstrdup(a->jid), xstrdup(jid), xstrdup(name), role};
}
static void left_all(const Acc *a) { // the whole account goes, and all that lay in it
    for (int i = 0; i < box_count(); i++) if (box_at(i)->account == a->id) left_note(a, SHARE_BOX, box_at(i)->jid);
    for (int i = 0; i < cal_count(); i++) if (cal_at(i)->account == a->id) left_note(a, SHARE_CALENDAR, cal_at(i)->jid);
    for (int i = 0; i < book_count(); i++) if (book_at(i)->account == a->id) left_note(a, SHARE_BOOK, book_at(i)->jid);
}
static const char *left_name(int up, const char *owner, ShareKind kind, const char *jid, Role *role, int *box) {
    for (int k = 1; k <= COUNT(parted) && k <= parted_n; k++) { // the last one first
        const typeof(parted[0]) *x = &parted[(parted_n - k) % COUNT(parted)];
        if (x->jid && x->up == up && x->kind == kind && str_eq(x->owner, owner) && str_eq(x->jid, jid)) { *role = x->role, *box = x->box; return x->name; }
    }
    return NULL;
}
static void word_whose(Word *w, const Acc *c) {
    const Account *m = c ? account_get(c->id) : NULL;
    if (m) set_text(&w->n.who, m->name ? m->name : ""), set_text(&w->n.who_email, m->email ? m->email : "");
}
static void coming_look(void) {
    bool any = false;
    for (int i = shares.n; i-- > 0;) {
        Word *x = &shares.v[i];
        if (x->ready) continue;
        const Acc *c = acc_of_owner(x->n.account, x->owner);
        const char *name = c ? shared_name(c->id, x->n.kind, x->jid, &x->n.role) : NULL;
        if (name && *name) set_text(&x->n.name, name), word_whose(x, c), x->ready = any = true, x->kept = false;
    }
    if (any) shares_keep(), model_changed(CH_ACCOUNTS);
}
static bool all_read; // see jmap_run_unlocked
static void shares_sure(void) { // what is to be told is certain on the disk: only then may the state behind it go there. Else it comes again after a restart
    bool any = false;
    for (int i = 0; i < accs.n; i++) any |= accs.v[i]->notes_at != NULL;
    if (!any || !local || !all_read || !jmap_db_commit(local, true)) return;
    for (int i = 0; i < accs.n; i++) {
        Acc *a = accs.v[i];
        if (!a->notes_at) continue;
        pthread_mutex_lock(&a->mu);
        free(a->share_said);
        a->share_said = a->notes_at;
        pthread_cond_signal(&a->wake);
        pthread_mutex_unlock(&a->mu);
        a->notes_at = NULL;
    }
}
static void shares_told(void *user) { // a moment after it was shown: ended in between, it is rather said twice than not at all
    (void)user;
    shares_timer = 0;
    shares_keep();
    shares_sure();
    for (int i = 0; i < accs.n && !shares_timer; i++) if (accs.v[i]->notes_at) shares_timer = loop_timer(30, shares_told, NULL); // a full disk, perhaps
}
int share_news(const ShareNews **out, int max) {
    int n = 0;
    for (int i = shares.n; i-- > 0;) if (!acc_of(shares.v[i].n.account)) word_drop(i);
    for (int i = 0; i < shares.n && (!out || n < max); i++) if (shares.v[i].ready) { if (!shares.v[i].no) shares.v[i].no = ++word_no; shares.v[i].n.owner = shares.v[i].owner, shares.v[i].n.no = shares.v[i].no; if (out) out[n] = &shares.v[i].n; n++; }
    return n;
}
void share_news_shown(const ShareNews *const *v, int n) {
    for (int k = 0; k < n; k++) { Word *w = (Word *)((char *)(uintptr_t)v[k] - offsetof(Word, n)); w->kept &= w->shown, w->shown = true; }
    shares_keep();
}
void share_news_told(const ShareNews *const *v, int n) {
    for (int k = 0; k < n; k++) ((Word *)((char *)(uintptr_t)v[k] - offsetof(Word, n)))->jid[0] = 0; // first which, for they move
    int left = 0;
    for (int i = 0; i < shares.n; i++) if (shares.v[i].jid[0]) shares.v[left++] = shares.v[i]; else word_over(&shares.v[i]), word_free(&shares.v[i]);
    shares.n = left;
    if (shares_timer) loop_cancel(shares_timer);
    shares_timer = loop_timer(1, shares_told, NULL);
}
static int by_time(const void *x, const void *y) {
    const Json *a = *(const Json *const *)x, *b = *(const Json *const *)y;
    const char *at = json_str(a, "created"), *bt = json_str(b, "created"), *ai = json_str(a, "id"), *bi = json_str(b, "id");
    const int d = strcmp(at ? at : "", bt ? bt : "");
    return d ? d : strcmp(ai ? ai : "", bi ? bi : ""); // several in one second: Stalwart counts its names up
}
static bool sees(const Json *rights) { return json_bool(rights, "mayReadItems", false) || json_bool(rights, "mayRead", false); } // of who may only see when one is busy nothing stands here
static bool rights_say(const Json *rights, const char *type) { // null: none. Else the one that counts has to stand there, and nothing but yes and no
    if (!rights || rights->type == J_NULL) return rights != NULL;
    if (rights->type != J_OBJ) return false;
    int times = 0;
    for (const Json *x = rights->child; x; x = x->next) { if (x->type != J_BOOL) return false; times += str_eq(x->key, str_eq(type, "AddressBook") ? "mayRead" : "mayReadItems"); }
    return times == 1;
}
bool jmap_note_reads(const Json *x) {
    const char *type = json_str(x, "objectType");
    if (type && !str_eq(type, "Mailbox") && !str_eq(type, "Calendar") && !str_eq(type, "AddressBook")) return true; // of files, say: nothing of that is here
    const char *owner = json_str(x, "objectAccountId"), *id = json_str(x, "objectId");
    return type && owner && strlen(owner) < 256 && id && strlen(id) < 256 && json_str(x, "created") && json_str(x, "objectAccountId") && *json_str(x, "objectAccountId") && json_str(x, "objectId") && *json_str(x, "objectId") && rights_say(json_get(x, "oldRights"), type) && rights_say(json_get(x, "newRights"), type);
}
static void word_add(Acc *a, const char *owner, ShareKind kind, const char *jid, bool gone, const Json *note) {
    const int was = word_find(a->id, owner, kind, jid);
    if (was >= 0) { // not told yet. What came and went, or went and came, is as it was before; and what is heard a second time is one word
        if (shares.v[was].n.gone == gone) return;
        const bool seen = shares.v[was].shown;
        word_drop(was);
        if (!seen) return;
    }
    for (int i = 0; i < a->without.n; i++) if (str_eq(a->without.v[i], owner)) return; // the person does not want to see what that one shares
    const Acc *c = acc_of_owner(a->id, owner);
    Word w = {.n = {.account = a->id, .kind = kind, .gone = gone, .who = xstrdup(""), .who_email = xstrdup("")}, .owner = xstrdup(owner), .jid = xstrdup(jid), .ready = gone};
    word_whose(&w, c);
    if (gone) {
        const char *name = c ? shared_name(c->id, kind, jid, &w.n.role) : NULL;
        if (name && kind == SHARE_BOX) w.n.box = model_box_id(c->id, jid);
        if (!name) name = left_name(a->id, owner, kind, jid, &w.n.role, &w.n.box);
        if (!name || !*name) name = json_str(note, "name");
        if (name && *name) w.n.name = xstrdup(name);
        const Json *by = json_get(note, "changedBy"); // its account went before the word came: whoever took it back, if that is the owner
        if (!c && str_eq(json_str(by, "principalId"), owner)) set_text(&w.n.who, json_str(by, "name") ? json_str(by, "name") : ""), set_text(&w.n.who_email, json_str(by, "email") ? json_str(by, "email") : "");
    }
    vec_push(&shares, w);
}
static void word_unclear(Acc *a, const Json *note) { // it was asked for twice, and cannot be read: that there was something is said, with what is known. That something was taken back is not made out of it
    const char *owner = json_str(note, "objectAccountId") ? json_str(note, "objectAccountId") : "", *jid = json_str(note, "id");
    const Json *by = json_get(note, "changedBy");
    if (strlen(owner) > 255) owner = "";
    if (!jid || strlen(jid) > 255 || word_find(a->id, owner, SHARE_BOX, jid) >= 0) return;
    for (int i = 0; i < a->without.n; i++) if (str_eq(a->without.v[i], owner)) return;
    Word w = {.n = {.account = a->id, .kind = SHARE_BOX, .unclear = true, .who = xstrdup(""), .who_email = xstrdup("")}, .owner = xstrdup(owner), .jid = xstrdup(jid), .ready = true};
    const Acc *c = acc_of_owner(a->id, owner);
    if (c) word_whose(&w, c); else if (json_str(by, "name") || json_str(by, "email")) set_text(&w.n.who, json_str(by, "name") ? json_str(by, "name") : ""), set_text(&w.n.who_email, json_str(by, "email") ? json_str(by, "email") : "");
    vec_push(&shares, w);
}
static const char *note_thing(const Json *x, char out[600]) { snprintf(out, 600, "%s/%s/%s", json_str(x, "objectType"), json_str(x, "objectAccountId"), json_str(x, "objectId")); return out; }
static const char *note_when(const Json *x, char out[400]) { snprintf(out, 400, "%.60s %.300s", json_str(x, "created"), json_str(x, "id") ? json_str(x, "id") : ""); return out; } // ordered as by_time
void jmap_run_share_notes(Acc *a, Post *p) {
    static const char *const TYPES[] = {[SHARE_BOX] = "Mailbox", [SHARE_CALENDAR] = "Calendar", [SHARE_BOOK] = "AddressBook"};
    if (!a) return;
    Vec(const Json *) v = {0};
    // Where an answer has left one out, it may come behind a newer one about the same thing: that is no news any more, whatever it says. Kept until all have come, also over a restart
    const bool whole = p->a && *p->a;
    char at_key[40], thing[600], when[400];
    snprintf(at_key, sizeof at_key, "share-at/%d", a->id);
    if (!a->note_at.n) {
        char *was = engine_load_blob(at_key);
        Arena arena = {0};
        for (const Json *x = was ? json_parse(&arena, was, strlen(was)) : NULL, *y = x ? x->child : NULL; y; y = y->next) if (y->type == J_STR) jmap_map_put(&a->note_at, y->key, y->str);
        arena_free(&arena);
        free(was);
    }
    for (const Json *x = p->json ? p->json->child : NULL; x; x = x->next) {
        if (!jmap_note_reads(x)) { word_unclear(a, x); continue; }
        const char *newest = jmap_map_get(&a->note_at, note_thing(x, thing));
        if (!newest || strcmp(note_when(x, when), newest) > 0) vec_push(&v, x);
    }
    if (v.n) qsort(v.v, (size_t)v.n, sizeof *v.v, by_time);
    #define SAME(x, y, what) str_eq(json_str(x, what), json_str(y, what))
    for (int i = 0; i < v.n; i++) { // each thing once: what there was before the first of them, and after the last
        const Json *first = v.v[i], *last = first;
        const char *owner = json_str(first, "objectAccountId"), *jid = json_str(first, "objectId");
        int kind = 0;
        bool before = false;
        for (int k = 0; k < i && !before; k++) before = SAME(v.v[k], first, "objectAccountId") && SAME(v.v[k], first, "objectType") && SAME(v.v[k], first, "objectId");
        while (kind < COUNT(TYPES) && !str_eq(json_str(first, "objectType"), TYPES[kind])) kind++;
        if (before || kind == COUNT(TYPES)) continue;
        for (int k = i + 1; k < v.n; k++) if (SAME(v.v[k], first, "objectAccountId") && SAME(v.v[k], first, "objectType") && SAME(v.v[k], first, "objectId")) last = v.v[k];
        Acc *c = acc_of_owner(a->id, owner);
        if (c) { // and what is there now, without waiting until it is asked again by itself
            pthread_mutex_lock(&c->mu);
            c->sync_now = true;
            pthread_cond_signal(&c->wake);
            pthread_mutex_unlock(&c->mu);
        }
        const bool had = sees(json_get(first, "oldRights")), has = sees(json_get(last, "newRights"));
        log_msg("shares: %s %.40s of %.40s: seen before %d, now %d", TYPES[kind], jid, owner, had, has);
        const int waits = word_find(a->id, owner, (ShareKind)kind, jid);
        if (had != has) word_add(a, owner, (ShareKind)kind, jid, had, last);
        else if (waits >= 0 && shares.v[waits].n.gone == has) word_drop(waits); // more has happened than these tell, and it is not true any more
    }
    #undef SAME
    if (!whole && v.n) {
        for (int i = 0; i < v.n; i++) jmap_map_put(&a->note_at, note_thing(v.v[i], thing), note_when(v.v[i], when)); // in their order: the last one stays
        JW w = {0};
        jw_obj(&w);
        for (u32 i = 0; i < a->note_at.cap; i++) if (jmap_set_at(&a->note_at, i)) jw_kstr(&w, jmap_set_at(&a->note_at, i), jmap_map_get(&a->note_at, jmap_set_at(&a->note_at, i)));
        jw_end_obj(&w);
        engine_save_blob(at_key, w.b.p);
        buf_free(&w.b);
    } else if (whole && a->note_at.n) jmap_set_free(&a->note_at), engine_save_blob(at_key, NULL);
    vec_free(&v);
    coming_look();
    shares_keep();
    if (p->a && *p->a) set_text(&a->notes_at, p->a);
    shares_sure();
    if (a->notes_at && !shares_timer) shares_timer = loop_timer(30, shares_told, NULL);
    model_changed(CH_ACCOUNTS);
}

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
    char *end; // not by sscanf: there may be 20,000
    const int account = (int)strtol(key + 3, &end, 10);
    if (end == key + 3 || *end != '/' || end[1] < '0' || end[1] > '9') return;
    const unsigned long long k = strtoull(end + 1, NULL, 10);
    Rec *r = jmap_rec_read(json, n);
    if (r) vec_push(&found, ((Found){account, k, r}));
}
// Drafts that the last run did not get rid of, as they stood in its orders: for the composer, whose own copy may be older (bring_back). Window only
typedef struct { int account; unsigned long long key; Draft d; } DraftWaits;
static Vec(DraftWaits) draft_waits;
static void draft_like(Draft *to, const Draft *from) { // all that an order says of it
    JW w = {0};
    jw_obj(&w); draft_put(&w, from, false); jw_end_obj(&w);
    Arena arena = {0};
    draft_take(json_parse(&arena, w.b.p, w.b.n), to);
    arena_free(&arena);
    wipe(w.b.p, w.b.n);
    buf_free(&w.b);
}
static bool draft_waits_past; // the letters of the last run are back, or there are none: nobody asks any more
static void draft_waits_free(int account) { // 0: of all
    for (int i = draft_waits.n; i-- > 0;) {
        if (account && draft_waits.v[i].account != account) continue;
        Draft *d = &draft_waits.v[i].d;
        char *const words[] = {d->subject, d->html, d->text};
        for (int k = 0; k < COUNT(words); k++) if (words[k]) wipe(words[k], strlen(words[k]));
        draft_free(d);
        vec_del(&draft_waits, i);
    }
    if (!draft_waits.n) vec_free(&draft_waits);
}
void engine_draft_waits_over(void) { draft_waits_past = true, draft_waits_free(0); }
static void draft_waits_find(void) {
    draft_waits_free(0);
    if (draft_waits_past) return;
    for (int i = 0; i < found.n; i++) {
        const Rec *r = found.v[i].rec;
        if (r->op->type != OP_DRAFT || !r->op->draft || !r->op->draft->mark || r->refusal) continue;
        DraftWaits w = {.account = found.v[i].account, .key = found.v[i].key};
        draft_like(&w.d, r->op->draft);
        vec_push(&draft_waits, w);
    }
}
bool engine_draft_waits(int account, const char *mark, Draft *out) {
    const DraftWaits *is = NULL;
    for (int i = 0; i < draft_waits.n; i++) if (draft_waits.v[i].account == account && str_eq(draft_waits.v[i].d.mark, mark) && (!is || draft_waits.v[i].key > is->key)) is = &draft_waits.v[i];
    char key[60];
    if (is) snprintf(key, sizeof key, "op/%d/%llu", account, is->key);
    if (!is || !jmap_db_has(local, key)) return false; // the server has it by now
    draft_like(out, &is->d);
    // What was only in memory lies sealed beside the order, and goes with it: as soon as the letter is saved once more. So the letter has its bytes at once, and not their name
    for (int i = 0; i < out->files.n; i++) {
        OutFile *f = &out->files.v[i];
        if (f->blob || f->data.n || !f->size || (f->path && f->stamp && draft_stamp(f->path) == f->stamp)) continue; // of one that has been read already only its sum says whether it is another one by now
        char name[80];
        Buf b = {0};
        snprintf(name, sizeof name, "%d/%llu/%d", account, is->key, i); // jmap_kept_name
        if (!jmap_kept_get(name, &b) || !b.n || !draft_is(f, b.p, b.n)) { buf_free(&b); continue; }
        free(f->path), f->path = NULL, free(f->was), f->was = NULL;
        f->data = b, f->sum = 0, f->size = b.n;
    }
    return true;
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
    if (ref && jid && (account = atoi(key + strlen("op-ref/")))) vec_push(&called, ((Name){account, atoll(line), xstrdup(ref), xstrdup(jid + 1)}));
    free(line);
}
typedef struct { int account; char *id; bool letter; } Sub;
static Vec(Sub) subs; // submissions of the runs before that are still to be deleted on the server, and letters
static Vec(Sub) overs; // letters that still bear the mark of an order that is over: "mark jid"
static void sub_key(int account, const char *id, char out[600]) { snprintf(out, 600, "op-sub/%d/%.500s", account, id); }
typedef struct { int account; Held h; } Hold;
static Vec(Hold) holds; // letters for later that the server holds, and their numbers in the outbox (held_note)
static void find_hold(const char *key, const char *v, size_t n, void *user) {
    (void)user;
    int account, at = 0;
    Arena arena = {0};
    const Json *j = json_parse(&arena, v, n);
    if (sscanf(key, "op-held/%d/%n", &account, &at) == 1 && at && key[at] && json_str(j, "id"))
        vec_push(&holds, ((Hold){account, {.email = xstrdup(key + at), .id = xstrdup(json_str(j, "id")), .temp = (int)json_int(j, "temp", 0), .at = json_int(j, "at", 0), .mid = json_str(j, "mid") ? xstrdup(json_str(j, "mid")) : NULL, .to = json_str(j, "to") ? xstrdup(json_str(j, "to")) : NULL, .doubt = json_bool(j, "doubt", false)}}));
    arena_free(&arena);
}
static void find_sub(const char *key, const char *v, size_t n, void *user) {
    (void)v; (void)n;
    int account, at = 0;
    if (sscanf(key, user ? "op-gone/%d/%n" : "op-sub/%d/%n", &account, &at) == 1 && at && key[at]) vec_push(&subs, ((Sub){account, xstrdup(key + at), user != NULL}));
}
// Letters of our own making that have to go from the server: older versions, copies for Bcc. The server could not do it when it was
// asked to ("serverUnavailable"), and the op that made them is over
static void find_over(const char *key, const char *v, size_t n, void *user) { // see jmap_bring_unmark
    (void)user;
    int account, at = 0;
    char both[700];
    if (sscanf(key, "op-over/%d/%n", &account, &at) != 1 || !at || !key[at] || !n || n > 47) return;
    snprintf(both, sizeof both, "%.*s %.600s", (int)n, v, key + at);
    vec_push(&overs, ((Sub){account, xstrdup(both), true}));
}
static void litter_key(int account, const char *id, char out[600]) { snprintf(out, 600, "op-gone/%d/%.500s", account, id); }
void jmap_litter_add(Acc *a, const char *id) {
    char key[600];
    if (!id || !*id || *id == '#' || jmap_strs_has(&a->litter, id)) return;
    jmap_strs_add(&a->litter, id);
    a->litter_at = MAX(a->litter_at, now_s() + 3);
    litter_key(a->id, id, key);
    jmap_db_put(local, key, "1", 1);
}
void jmap_litter_tried(Acc *a, const char *id, const char *letter) { // "1" and the letter
    char key[600], is[20];
    if (!id || !*id || *id == '#') return;
    jmap_litter_add(a, id);
    litter_key(a->id, id, key);
    snprintf(is, sizeof is, "1%.16s", letter);
    jmap_db_put(local, key, is, strlen(is));
}
bool jmap_litter_of(const Acc *a, const char *id, const char *letter) {
    char key[600];
    Buf b = {0};
    litter_key(a->id, id, key);
    const bool is = *letter && jmap_db_get(local, key, &b) && b.n == strlen(letter) + 1 && !memcmp(b.p + 1, letter, b.n - 1);
    buf_free(&b);
    return is;
}
// ── A letter that may be there twice ────────────────────────────
// A server that finds things by an index of its own may not find what came a moment ago (TMail: some seconds). When the answer to a new letter was lost and it is not found, it is made
// again, and the first one shows up later: so it is looked for some more times (1143)
static void twin_key(int account, const char *mid, char out[600]) { snprintf(out, 600, "op-twin/%d/%.500s", account, mid); }
static void twin_put(Acc *a, Twin t) {
    char key[600];
    twin_key(a->id, t.mid, key);
    Buf v = {0};
    buf_fmt(&v, "%s %lld", t.kept, (long long)t.since);
    jmap_db_put(local, key, v.p, v.n);
    buf_free(&v);
    vec_push(&a->twins, t);
}
void jmap_twin_gone(Acc *a, int i) {
    char key[600];
    twin_key(a->id, a->twins.v[i].mid, key);
    jmap_db_del(local, key);
    free(a->twins.v[i].mid); free(a->twins.v[i].kept);
    vec_del(&a->twins, i);
}
extern atomic_int jmap_twin_in; // jmap_send.c
void jmap_twin_add(Acc *a, const char *mid, const char *kept) {
    for (int i = a->twins.n; i-- > 0;) if (str_eq(a->twins.v[i].mid, mid)) jmap_twin_gone(a, i);
    twin_put(a, (Twin){xstrdup(mid), xstrdup(kept), now_s() + jmap_twin_in / 1000., 0, time(NULL), false});
}
void jmap_twins_adopt(Acc *a) { // on the worker, whose list it is
    pthread_mutex_lock(&a->mu);
    for (int i = 0; i < a->twins_late.n; i++) vec_push(&a->twins, a->twins_late.v[i]);
    a->twins_late.n = 0;
    pthread_mutex_unlock(&a->mu);
}
typedef struct { int account; Twin t; } TwinOf;
static Vec(TwinOf) twins_found; // for the accounts, once they are there
static void find_twin(const char *key, const char *v, size_t n, void *user) {
    (void)user;
    int account, at = 0;
    if (sscanf(key, "op-twin/%d/%n", &account, &at) != 1 || !at || !key[at]) return;
    char *kept = xstrndup(v, n), *since = strchr(kept, ' '); // since: not in those of earlier versions of the program
    if (since) *since++ = 0;
    vec_push(&twins_found, ((TwinOf){account, {xstrdup(key + at), kept, 0, 0, since ? atoll(since) : time(NULL), false}}));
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
    jmap_over_forget(a);
    jmap_litter_adopt(a);
    while (a->litter.n) { char *id = xstrdup(a->litter.v[0]); jmap_litter_gone(a, id); free(id); }
    jmap_twins_adopt(a);
    while (a->twins.n) jmap_twin_gone(a, 0);
    pthread_mutex_lock(&a->mu);
    Strs mine = {0};
    Vec(Ref) refs = {0};
    for (int i = 0; i < a->mine.n; i++) vec_push(&mine, a->mine.v[i]);
    a->mine.n = 0;
    for (int i = a->refs.n; i-- > 0;) if (*a->refs.v[i].jid != '#') { vec_push(&refs, a->refs.v[i]); vec_del(&a->refs, i); a->ref_known = INT_MAX; } // "#17" for "#25" says only that both are the same draft
    pthread_mutex_unlock(&a->mu);
    for (int i = 0; i < mine.n; i++) sub_key(a->id, mine.v[i], key), jmap_db_del(local, key);
    for (int i = 0; i < refs.n; i++) {
        if (ref_lasts(refs.v[i].ref)) ref_key(a->id, refs.v[i].ref, key), jmap_db_del(local, key);
        free(refs.v[i].ref); free(refs.v[i].jid);
    }
    jmap_strs_free(&mine);
    vec_free(&refs);
}
static void seen_set(Acc *a, const char *mark) { // read by others under mu, and here without
    pthread_mutex_lock(&a->mu);
    snprintf(a->whose_seen, sizeof a->whose_seen, "%.16s", mark);
    pthread_mutex_unlock(&a->mu);
}
void jmap_run_whose(Acc *a, Post *p) { if (a) seen_set(a, p->a); }
void jmap_store_now(const Acc *a, char out[17]) { // before the first look of this run it is as the disk says
    pthread_mutex_lock(&((Acc *)a)->mu);
    memcpy(out, *a->whose_is ? a->whose_is : a->whose_seen, 17);
    pthread_mutex_unlock(&((Acc *)a)->mu);
}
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
    for (int i = overs.n; i-- > 0;) if (overs.v[i].account == a->id) vec_push(&a->over_late, overs.v[i].id), vec_del(&overs, i);
    for (int i = twins_found.n; i-- > 0;) if (twins_found.v[i].account == a->id) { vec_push(&a->twins_late, twins_found.v[i].t); vec_del(&twins_found, i); }
    for (int i = subs.n; i-- > 0;) if (subs.v[i].account == a->id) { if (subs.v[i].letter) vec_push(&a->litter_late, subs.v[i].id); else if (jmap_strs_has(&a->mine, subs.v[i].id)) free(subs.v[i].id); else vec_push(&a->mine, subs.v[i].id); vec_del(&subs, i); }
    pthread_mutex_unlock(&a->mu);
    enum { KEEP_DAYS = 60 };
    int rest = 0;
    for (int i = 0; i < called.n; i++) {
        Name *x = &called.v[i];
        if (x->account != a->id) { called.v[rest++] = *x; continue; }
        bool known = idle && x->at < time(NULL) - (i64)KEEP_DAYS * 86400; // nothing waits that could say it
        if (known) { char key[80]; ref_key(a->id, x->ref, key); jmap_db_del(local, key); }
        pthread_mutex_lock(&a->mu);
        known |= ref_place(a, x->ref) >= 0;
        if (!known) vec_push(&a->refs, ((Ref){x->ref, x->jid}));
        pthread_mutex_unlock(&a->mu);
        if (known) { free(x->ref); free(x->jid); }
    }
    called.n = rest;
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
bool engine_all_shown(int account) { const Acc *a = engine_is_demo() ? NULL : acc_of(account); return a && a->loaded && !a->showing && all_read; }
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
extern __typeof(mail_certain_when) mail_certain_when __attribute__((weak)); // draft.c; single tests go without
static bool peers_noted(void) { // written down, in this order: a thread of the store sees to it, the window waits for this lock (890)
    const bool was = jmap_db_hurry(true);
    pthread_mutex_lock(&peers_mu);
    const bool ok = peers_there;
    if (ok) jmap_db_commit(local, false);
    pthread_mutex_unlock(&peers_mu);
    jmap_db_hurry(was);
    if (ok && mail_certain_when) mail_certain_when(); // and on the disk for certain as soon as that can be: a power cut must not bring back a key that is not trusted any more
    return ok;
}
// Each run has an entry of its own for him: what an earlier one has noted cannot be read as long as the store is closed, and must not be written over (800)
static u32 peers_run_no;
static bool peer_late(const char *addr, const void *p, size_t n) {
    char key[400];
    const size_t len = (size_t)snprintf(key, sizeof key, PEER_LATE "%.320s", addr);
    const bool was = jmap_db_hurry(true); // the window takes that lock as well: a thread of the store sees to it (890)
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
    jmap_db_hurry(was);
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
static const PeerStore PEERS = {peers_open, peer_get, peer_put, peers_clear, peers_sure, peers_noted, peer_late, peer_waits};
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
        jmap_db_hurry(true);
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
    for (int i = 0; i < overs.n; i++) free(overs.v[i].id);
    vec_free(&overs);
    for (int i = 0; i < holds.n; i++) { free(holds.v[i].h.email); free(holds.v[i].h.id); free(holds.v[i].h.mid); free(holds.v[i].h.to); }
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
static void find_said(const char *key, const char *v, size_t n, void *user) {
    char *s = xstrndup(v, n);
    if (said_over(s, time(NULL))) jmap_strs_add(user, key);
    free(s);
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
#define KEPT_LEFT "kept-left" // an account was removed: sealed copies that nothing names may be of that one
static bool no_accounts; // the list was read, and there is none in it: they were removed, not lost
static bool accounts_unread; // the list is there and could not be read: it is not written over, the accounts in it are nowhere else
double jmap_accounts_wait = 10; // seconds, until it is tried again
static bool accounts_due, accounts_said; // what is in memory is not on the disk yet; and that is known
static int accounts_no; // the last one that was given to be written
static void accounts_saved(void *user, int why);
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
    accounts_due = true;
    file_later(accounts_path(), w.b.p, w.b.n, 0600 | FILE_KEEP, accounts_saved, (void *)(intptr_t)++accounts_no);
    buf_free(&w.b);
}
static void accounts_saved(void *user, int why) {
    if ((intptr_t)user != accounts_no) return; // a later one is on its way
    const bool ok = !why, full = why == ENOSPC || why == EDQUOT;
    if (!ok) log_msg("engine: cannot write %s", accounts_path());
    if (full && !accounts_said && accs.n) model_op_failed(&(Op){.type = OP_KEYWORDS, .account = accs.v[accs.n - 1]->id}, tr("The disk is full. Nothing is kept on this computer until there is room on it."));
    accounts_due = accounts_said = !ok; // said once, and written as soon as it goes
    if (!ok && !accounts_timer) accounts_timer = loop_timer(jmap_accounts_wait, accounts_later, NULL);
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
static int found_by_key(const void *x, const void *y) { const u64 a = ((const Found *)x)->key, b = ((const Found *)y)->key; return (a > b) - (a < b); }
static void adopt(Acc *a) { // what the last run did not get done
    bool any = false;
    // The older ones first, here as well: an order that calls another one off has to find it (shadow_add), or a letter that was taken back is shown in neither account until there is a line
    if (found.n) qsort(found.v, (size_t)found.n, sizeof *found.v, found_by_key);
    for (int i = 0; i < found.n; i++) any |= found.v[i].account == a->id && !strange(a, found.v[i].rec);
    names_adopt(a, !any);
    for (int i = 0; i < found.n; i++) { // the version before this one did not say with a number what is called off: it is known by the name that we gave it, or by what came of that
        Op *o = found.v[i].rec->op;
        if (found.v[i].account != a->id || o->type != OP_DEL || !o->back || !o->n || o->temp) continue;
        for (int k = 0; k < i && !o->temp; k++) {
            const Rec *made = found.v[k].rec;
            char ref[16];
            if (found.v[k].account != a->id || made->op->type != OP_PUT || made->op->temp <= 0 || !str_eq(made->op->kind, o->kind)) continue;
            snprintf(ref, sizeof ref, "#%d", made->op->temp);
            char *is = jmap_ref_find(a, ref);
            if (str_eq(o->jids[0], ref) || str_eq(o->jids[0], is) || str_eq(o->jids[0], made->ours)) o->temp = made->op->temp;
            free(is);
        }
    }
    for (int i = 0; i < found.n; i++) if (found.v[i].account == a->id && !strange(a, found.v[i].rec)) jmap_refs_in(a, found.v[i].rec); // before anybody sees them
    // A contact or an event was moved here, and back at once: it lies where it was, and is shown there from the first moment. jmap_ops_take writes it down
    for (int i = 0; i < found.n; i++) for (int k = 0; k < i && found.v[i].account == a->id && found.v[i].rec->op->back; k++) if (found.v[k].account == a->id && jmap_calls_off(found.v[i].rec, found.v[k].rec)) found.v[k].rec->op->from = 0;
    pthread_mutex_lock(&a->mu);
    int rest = 0;
    for (int i = 0; i < found.n; i++) {
        if (found.v[i].account != a->id || strange(a, found.v[i].rec)) { found.v[rest++] = found.v[i]; continue; }
        Rec *r = found.v[i].rec;
        r->key = found.v[i].key;
        r->uid = ++last_uid;
        r->op->account = a->id;
        r->late = true;
        // When a letter was tried the last time is not certain: the order is written before it goes, a slow disk may take half a minute for that, and a power cut the note that it went only then.
        // But not after that run had ended: so the server is given its time to finish with it from now on, or a second one would be made beside the one that it makes late
        if (((r->op->type == OP_BRING || r->op->type == OP_SEND) && r->tried) || (r->op->type == OP_FILED && r->tried_at > 0)) r->tried_at = time(NULL);
        jmap_rec_due(r, jmap_rec_files(a, r));
        // Early builds put ids of other accounts into some ops (an older draft, what a letter answers).
        // Where there never was more than one account they are ours. Else no letter is deleted on their word: an older
        // version of a draft may stay. The rest is looked at before it is used (jmap_ops_take, jmap_run_send)
        if (accs.n == 1 && next_id == 2) r->own = true;
        if (!r->own) jmap_strs_free(&r->replaces);
        if (!r->refusal) shadow_add(a, r); // else things are as the server has them
        for (int k = 0; !r->refusal && r->op->back && k < a->incoming.n; k++) if (jmap_calls_off(r, a->incoming.v[k])) { char ref[16]; snprintf(ref, sizeof ref, "#%d", a->incoming.v[k]->op->temp); jmap_set_add(&a->shadows.v[a->shadows.n - 1].ids, ref); } // nor is it shown here, where the order may have the server's name for it by now
        if (r->op->type == OP_SEND && !r->refusal && (r->tried || r->submission || r->some || jmap_begun(r))) vec_push(&a->wired, ((Wired){r->op->temp, 0}));
        else if (r->op->type == OP_SEND && model_undone(r->op->temp)) vec_push(&a->taken, r->op->temp); // the run ended between the word and the order: that comes from model_outgoing
        vec_push(&a->incoming, r);
    }
    found.n = rest;
    if (a->incoming.n) qsort(a->incoming.v, (size_t)a->incoming.n, sizeof *a->incoming.v, rec_by_key); // the older ones first
    pthread_cond_signal(&a->wake);
    pthread_mutex_unlock(&a->mu);
    if (a->shadows.n) qsort(a->shadows.v, (size_t)a->shadows.n, sizeof *a->shadows.v, shadow_by_key); // the last word is laid on top
    if (a->loaded) twins_back(a), show_waiting(a);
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
static bool taken_home(const Found *made, u64 before) { // was that move called off before this? Then nothing gives its deletion again, and what is to be deleted where it was is meant so: by the person, or by a later move. An older one is the move's own. Without a number: of the version before (adopt)
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", made->rec->op->temp);
    for (int i = 0; i < found.n; i++) {
        const Op *o = found.v[i].rec->op;
        if (found.v[i].account == made->account && found.v[i].key < before && (jmap_calls_off(found.v[i].rec, made->rec) || (o->type == OP_DEL && o->back && o->n && !o->temp && str_eq(o->kind, made->rec->op->kind) && (str_eq(o->jids[0], ref) || str_eq(o->jids[0], made->rec->ours))))) return true;
    }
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
    Strs merged = {0};
    jmap_db_each(local, "op-with/", find_with, &merged);
    jmap_db_each(local, "op-ref/", find_name, NULL);
    jmap_db_each(local, "op-sub/", find_sub, NULL);
    jmap_db_each(local, "op-gone/", find_sub, &subs);
    jmap_db_each(local, "op-over/", find_over, NULL);
    jmap_db_each(local, "op-held/", find_hold, NULL);
    jmap_db_each(local, "op-twin/", find_twin, NULL);
    jmap_db_each(local, SEALED_KEY, find_sealed, &old_notes);
    jmap_db_each(local, "op-posted/", find_sealed, &old_notes);
    jmap_db_each(local, "op-saved/", find_sealed, &old_notes);
    jmap_db_each(local, "op-back/", find_sealed, &old_notes);
    jmap_db_each(local, "op-over/", find_sealed, &old_notes);
    if (old_notes.n) loop_timer(jmap_notes_wait, notes_over, (void *)(intptr_t)p->num);
    Strs said = {0}; // answers to days that are over
    jmap_db_each(local, "op-said/", find_said, &said);
    for (int i = 0; i < said.n; i++) jmap_db_del(local, said.v[i]);
    jmap_strs_free(&said);
    jmap_db_each(local, "op-sent/", find_news, &news);
    for (int i = 0; i < news.n; i++) if (news.v[i].how == SENT_YES && !jmap_set_has(&went_told, news.v[i].key)) jmap_map_put(&went_told, news.v[i].key, "told");
    Backs backs = {0};
    jmap_db_each(local, "op-posted/", find_back, &backs);
    Strs doubts = {0};
    jmap_db_each(local, "op-doubt/", find_doubt, &doubts);
    jmap_strs_free(&shares_old);
    jmap_db_each(local, SHARES_BLOB "/", find_doubt, &shares_old);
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
            for (int x = 0; x < a->untold.n; x++) known |= a->untold.v[x]->key == found.v[i].key;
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
    Set leaves = {0}; // an address book that moves is 20,000 of each
    for (int i = 0; i < found.n; i++) if (found.v[i].rec->op->type == OP_PUT && found.v[i].rec->op->from && found.v[i].rec->op->from_jid) jmap_set_add(&leaves, found.v[i].rec->op->from_jid);
    for (int i = 0; i < found.n;) { // what has moved into another account is deleted in its old one in one record with the end of the move. The version before this one wrote two: where the move is there still it
        const Op *o = found.v[i].rec->op; // is asked once more, and gives that order again. Taken back before that, the order would go all the same
        bool again = false;
        for (int k = 0; k < found.n && o->type == OP_DEL && o->quiet && !o->back && o->n == 1 && !again && jmap_set_has(&leaves, o->jids[0]); k++) {
            const Rec *m = found.v[k].rec;
            again = m->op->type == OP_PUT && !m->refusal && m->op->from == found.v[i].account && found.v[k].key < found.v[i].key && str_eq(m->op->kind, o->kind) && str_eq(m->op->from_jid, o->jids[0]) && !taken_home(&found.v[k], found.v[i].key);
        }
        if (!again) { i++; continue; }
        char key[60];
        snprintf(key, sizeof key, "op/%d/%llu", found.v[i].account, (unsigned long long)found.v[i].key);
        jmap_db_del(local, key);
        jmap_rec_free(found.v[i].rec);
        vec_del(&found, i);
    }
    jmap_set_free(&leaves);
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
    for (int i = 0; i < found.n; i++) { // before anybody compares them (jmap_ops.c, waits)
        const Rec *r = found.v[i].rec;
        char *message = r->op->type == OP_SEND && r->op->draft && !r->op->draft->sign && !r->op->draft->encrypt ? open_message(found.v[i].account, found.v[i].key, r) : NULL;
        if (message) model_answer_name(r->op->draft, message);
        free(message);
    }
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
    draft_waits_find();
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
        if (!*a->whose_seen && jmap_db_get(local, key, &b) && b.n > 17) seen_set(a, b.p);
        buf_free(&b);
        snprintf(key, sizeof key, "op-were/%d", a->id);
        const bool were = jmap_db_get(local, key, &b);
        pthread_mutex_lock(&a->mu);
        if (were && !*a->whose_were) snprintf(a->whose_were, sizeof a->whose_were, "%s", b.p ? b.p : "");
        pthread_mutex_unlock(&a->mu);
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
    shares_again();
    shares_sure();
    peers_begin();
    removed_again();
    for (int i = 0; i < backs.n; i++) for (int k = 0; k < backs.v[i].files && (backs.v[i].back || mail_outbox_has(backs.v[i].letter)); k++) { // it is open again, or can still be taken back
        char name[80];
        kept_back_name(backs.v[i].letter, backs.v[i].sent, k, name), jmap_strs_add(&kept, name);
    }
    vec_free(&backs);
    jmap_db_each(local, "op-back/", find_copies, &kept);
    // Last of all: the ops and the outbox have been read
    const bool nobody = no_accounts && !accs.n && !found.n && !outbox_count(), left = removed.n || jmap_db_has(local, KEPT_LEFT);
    bool certain = false;
    if ((nobody || left) && !orphans.n) jmap_kept_sweep_all(local, (const char *const *)kept.v, kept.n, &certain);
    else jmap_kept_sweep(local, (const char *const *)kept.v, kept.n);
    if (left && certain && !removed.n) jmap_db_del(local, KEPT_LEFT), jmap_db_commit(local, false); // while anything is uncertain the next start tries again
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
    for (int i = 0; i < T_COUNT; i++) { free(a->pushed[i]); free(a->state[i]); free(a->bound[i]); jmap_set_free(&a->known[i]); }
    for (int i = 0; i < a->incoming.n; i++) jmap_rec_free(a->incoming.v[i]);
    for (int i = 0; i < a->refused.n; i++) jmap_rec_free(a->refused.v[i]);
    for (int i = 0; i < a->untold.n; i++) jmap_rec_free(a->untold.v[i]);
    for (int i = 0; i < a->ops.n; i++) jmap_rec_free(a->ops.v[i]);
    for (int i = 0; i < a->boxes.n; i++) { Box *b = &a->boxes.v[i]; free(b->jid); free(b->name); free(b->role); free(b->parent); }
    for (int i = 0; i < a->held.n; i++) { free(a->held.v[i].email); free(a->held.v[i].id); free(a->held.v[i].mid); free(a->held.v[i].to); }
    for (int i = 0; i < a->held_late.n; i++) { free(a->held_late.v[i].email); free(a->held_late.v[i].id); free(a->held_late.v[i].mid); free(a->held_late.v[i].to); }
    vec_free(&a->held_late);
    for (int i = 0; i < a->ages.n; i++) free(a->ages.v[i].id);
    vec_free(&a->ages);
    for (int i = 0; i < a->refs.n; i++) { free(a->refs.v[i].ref); free(a->refs.v[i].jid); }
    free(a->share_said); free(a->notes_at);
    vec_free(&a->share_asked); jmap_set_free(&a->note_at);
    jmap_set_free(&a->came_in); jmap_set_free(&a->made); jmap_set_free(&a->shared); jmap_set_free(&a->unsaid); jmap_set_free(&a->notes_had); jmap_set_free(&a->notes_odd); jmap_set_free(&a->uids); jmap_set_free(&a->uid_of); jmap_set_free(&a->uid_more); jmap_strs_free(&a->lacking); jmap_set_free(&a->photos); jmap_set_free(&a->shown); jmap_set_free(&a->looked); jmap_set_free(&a->nothing); jmap_set_free(&a->buried); jmap_set_free(&a->broken); jmap_strs_free(&a->reread); jmap_strs_free(&a->unsure); jmap_strs_free(&a->gone_boxes); jmap_strs_free(&a->mine); jmap_strs_free(&a->litter); jmap_strs_free(&a->litter_late); for (int i = 0; i < a->twins.n; i++) free(a->twins.v[i].mid), free(a->twins.v[i].kept); for (int i = 0; i < a->twins_late.n; i++) free(a->twins_late.v[i].mid), free(a->twins_late.v[i].kept); vec_free(&a->twins); vec_free(&a->twins_late); vec_free(&a->taken); vec_free(&a->wired); jmap_uploads_forget(a); vec_free(&a->ups);
    for (int i = 0; i < a->shadows.n; i++) shadow_free(&a->shadows.v[i]);
    vec_free(&a->gens); vec_free(&a->incoming); vec_free(&a->refused); vec_free(&a->untold); jmap_late_gone(a); jmap_strs_free(&a->over_ids); jmap_strs_free(&a->over_marks); jmap_strs_free(&a->over_late); vec_free(&a->ops); vec_free(&a->boxes); vec_free(&a->held); vec_free(&a->refs); free(a->ref_at);
    jmap_set_free(&a->named);
    vec_free(&a->shadows); vec_free(&a->clients); vec_free(&a->jobs); vec_free(&a->uploading); vec_free(&a->unwanted);
    for (int i = 0; i < a->principals.n; i++) principal_drop(a->principals.v[i]);
    vec_free(&a->principals);
    jmap_strs_free(&a->hosts); jmap_strs_free(&a->older); jmap_strs_free(&a->fill.todo); jmap_strs_free(&a->fill.recheck); jmap_strs_free(&a->prefetch); jmap_strs_free(&a->exceptions); jmap_strs_free(&a->healed); jmap_strs_free(&a->healed_was);
    free(a->event_state); free(a->only_in); free(a->seen_state);
    jmap_set_free(&a->fill.seen);
    pthread_cond_destroy(&a->wake); pthread_cond_destroy(&a->slot); pthread_cond_destroy(&a->job);
    pthread_mutex_destroy(&a->mu);
    free(a);
}
void jmap_acc_end_prev(Acc *a) {
    pthread_mutex_lock(&a->mu); // the interface looks into it (too_late)
    Acc *old = a->prev;
    a->prev = NULL;
    pthread_mutex_unlock(&a->mu);
    if (old) acc_end(old, true);
}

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
    no_accounts = false;
    if (late_read(accounts_path(), &b)) {
        const Json *j = json_parse(&arena, b.p, b.n), *list = json_get(j, "accounts");
        accounts_unread = !list;
        no_accounts = list && list->type == J_ARR && !list->child;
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
static bool removed_there(int id) { // does the list on the disk say so?
    Buf b = {0};
    Arena arena = {0};
    bool is = false;
    if (read_file(accounts_path(), &b)) {
        const Json *gone = json_get(json_parse(&arena, b.p, b.n), "removed");
        for (const Json *x = gone && gone->type == J_ARR ? gone->child : NULL; x; x = x->next) is |= json_int(x, "id", 0) == id;
    }
    arena_free(&arena);
    buf_free(&b);
    return is && sync_path(accounts_path()) && folders_sure(dir_data(), 1); // after a power cut too: the list from before, and nothing of the account, would be worse than both
}
static void reaped(void) {
    pthread_mutex_lock(&reap_mu);
    reaping--;
    pthread_cond_broadcast(&reap_cv);
    pthread_mutex_unlock(&reap_mu);
}
static void *reap(void *user) {
    dirs_stay(NULL); // the demo may begin before this is over
    Acc *a = user;
    char file[40];
    snprintf(file, sizeof file, "mail-%d", a->id);
    const int gone = a->id;
    Cred *cred = a->parent ? NULL : jmap_cred_ref(a->cred); // that of a shared account is somebody else's to forget
    jmap_acc_quiet(a);
    // A list that still names it, and nothing left of it, would be an account that is empty after the next start. On a full disk the cache goes first: that makes room
    bool listed = true, room = false;
    while (listed && !atomic_load(&quitting)) {
        jmap_late_through();
        if ((listed = !removed_there(gone))) { if (!room) room = cache_emptied(); nanosleep(&(struct timespec){0, 100000000}, NULL); }
    }
    if (listed) { // the program ends, and that was never said for certain: it is as it was
        acc_end(a, true);
        jmap_cred_drop(cred);
        reaped();
        return NULL;
    }
    if (local) jmap_db_put(local, KEPT_LEFT, "1", 1), jmap_db_commit(local, false); // what an end in the wrong moment may leave now, the next start clears up
    blobs_gone(gone);
    for (int i = 0; i < a->ops.n; i++) jmap_rec_forget(a, a->ops.v[i]);
    for (int i = 0; i < a->incoming.n; i++) jmap_rec_forget(a, a->incoming.v[i]);
    for (int i = 0; i < a->refused.n; i++) jmap_rec_forget(a, a->refused.v[i]);
    untold_over(a, NULL, 0);
    jmap_over_forget(a);
    jmap_litter_adopt(a);
    while (a->litter.n) { char *id = xstrdup(a->litter.v[a->litter.n - 1]); jmap_litter_gone(a, id); free(id); }
    jmap_twins_adopt(a);
    while (a->twins.n) jmap_twin_gone(a, 0);
    while (a->mine.n) { char *id = xstrdup(a->mine.v[a->mine.n - 1]); jmap_sub_forget(a, id); free(id); }
    refs_none(a);
    jmap_held_known(a);
    jmap_held_forget(a);
    char key[40];
    snprintf(key, sizeof key, "op-whose/%d", a->id); jmap_db_del(local, key);
    snprintf(key, sizeof key, "op-were/%d", a->id); jmap_db_del(local, key);
    snprintf(key, sizeof key, "op-known/%d", a->id); jmap_db_del(local, key);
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
    reaped();
    return NULL;
}
static void reap_start(Acc *a) {
    pthread_mutex_lock(&reap_mu);
    reaping++;
    pthread_mutex_unlock(&reap_mu);
    loop_thread(reap, a);
}
void jmap_run_removed(Acc *none, Post *p) {
    (void)none;
    if (!started || p->num != atomic_load(&run_no)) return; // the next run does it once more
    for (int i = removed.n; i-- > 0;) {
        if ((u64)removed.v[i].id != p->uid) continue;
        jmap_kept_forgotten_gone(); // sealed copies that nothing names may be of that one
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
    pthread_mutex_lock(&here_lock); vec_free(&here_now); pthread_mutex_unlock(&here_lock); // the next run hears it anew
    if (!ended(0)) return;
    draft_waits_free(0), draft_waits_past = false;
    jmap_set_free(&went_told);
    jmap_flows_end();
    while (granted.n) granted_drop(0);
    vec_free(&granted);
    if (!started) { close_files(); return; }
    if (accounts_due) accounts_save(); // the last chance
    if (shares_timer) loop_cancel(shares_timer), shares_told(NULL);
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
    for (int i = 0; i < shares.n; i++) word_free(&shares.v[i]); // what was told has gone from the disk above; the others stay there
    shares.n = shares_over.n = word_no = 0;
    vec_free(&shares);
    for (int i = 0; i < COUNT(parted); i++) free(parted[i].jid), free(parted[i].name), parted[i].jid = parted[i].name = NULL;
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
    a->over = old->over, shadows_now++, named_now++;
    old->shadows.v = NULL; old->shadows.n = old->shadows.cap = old->over = 0;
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
    draft_waits_free(id);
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
    accounts_save(); // nothing is deleted before that is certain: see reap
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
atomic_int jmap_people = 200;
void jmap_run_shared(Acc *a, Post *p) {
    if (!a || a->parent) return;
    // jmap_people are shown, as each has its own workers and store. Whoever is shown stays, wherever he stands in the session: only one that it does not name at all has gone
    int shown = 0, beyond = 0;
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
        if (accs.v[i]->shadows.n > accs.v[i]->over) {
            char why[ERR_TEXT];
            snprintf(why, sizeof why, tr("What you did last in what %.150s shares with you was not done: it is no longer shared."), accs.v[i]->name && *accs.v[i]->name ? accs.v[i]->name : accs.v[i]->email);
            model_op_failed(&(Op){.type = OP_KEYWORDS, .account = a->id}, why);
        }
        left_all(accs.v[i]);
        by_server = true;
        account_remove(accs.v[i]->id);
        by_server = false;
        changed = true;
    }
    for (int i = 0; i < accs.n; i++) shown += accs.v[i]->parent == a->id;
    for (int k = 0; k + 2 < p->n; k += 3) {
        Acc *c = NULL;
        bool unwanted = false;
        for (int i = 0; i < accs.n; i++) if (accs.v[i]->parent == a->id && str_eq(accs.v[i]->jid, p->ids[k])) c = accs.v[i];
        for (int i = 0; i < a->without.n; i++) unwanted |= str_eq(a->without.v[i], p->ids[k]);
        if (unwanted) continue;
        if (!c && shown >= jmap_people) { beyond++; continue; }
        if (!c) {
            shown++;
            c = acc_beside(a, next_id++, p->ids[k], p->ids[k + 1], 0);
            acc_start(c);
            changed = true;
        }
        Account *m = account_get(c->id);
        if (m) m->readonly = *p->ids[k + 2];
    }
    if (beyond > a->beyond) {
        char why[ERR_TEXT];
        snprintf(why, sizeof why, tr("More people share something with you than Fosta can show: %d of them are left out."), beyond);
        model_op_failed(&(Op){.type = OP_KEYWORDS, .account = a->id}, why);
    }
    a->beyond = beyond;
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
