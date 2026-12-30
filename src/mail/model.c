// Where the mail lives: accounts, mailboxes, emails, threads, labels. Everything
// is found by small ids that index arrays; the engine's names lead to them
// through hashes.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include <time.h>

Model m;
__attribute__((weak)) const char *tr(const char *english) { return english; } // where the interface is not there: in tests
i64 clock_shift;
i64 clock_now(void) { return (i64)time(NULL) + clock_shift; }

// ── Hash → id: open addressing; a removed slot keeps its hash ───
static u64 hash_seed(void) {
    static u64 seed;
    if (!seed) { random_bytes(&seed, sizeof seed); seed |= 1; }
    return seed;
}
u64 jid_hash(int account, const char *s) {
    s = s ? s : "";
    u64 h = hash_bytes(s, strlen(s), hash_seed() + (u64)account * 0x9E3779B97F4A7C15u);
    return h ? h : 1;
}
u64 key_nocase(const char *s) {
    char t[320];
    size_t n = 0;
    for (; s && *s && n < sizeof t; s++) t[n++] = (char)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s);
    u64 h = hash_bytes(t, n, hash_seed());
    return h ? h : 1;
}
static u32 dict_slot(const Dict *d, u64 h) {
    u32 mask = (u32)d->cap - 1, i = (u32)(h >> 7) & mask;
    while (d->h[i] && d->h[i] != h) i = (i + 1) & mask;
    return i;
}
int dict_get(const Dict *d, u64 h) { return d->cap ? d->v[dict_slot(d, h)] : 0; }
void dict_set(Dict *d, u64 h, int v) {
    if (!d->cap || d->used * 10 >= d->cap * 6) {
        if (!v && !dict_get(d, h)) return;
        Dict old = *d;
        int live = 0;
        for (int i = 0; i < old.cap; i++) live += old.v[i] != 0;
        int cap = 64;
        while (cap * 3 < (live + 1) * 10) cap *= 2;
        *d = (Dict){xcalloc((size_t)cap, sizeof(u64)), xcalloc((size_t)cap, sizeof(int)), cap, live};
        for (int i = 0; i < old.cap; i++)
            if (old.v[i]) { u32 s = dict_slot(d, old.h[i]); d->h[s] = old.h[i]; d->v[s] = old.v[i]; }
        free(old.h); free(old.v);
    }
    u32 s = dict_slot(d, h);
    if (!d->h[s]) { if (!v) return; d->h[s] = h; d->used++; }
    d->v[s] = v;
}
void dict_free(Dict *d) { free(d->h); free(d->v); *d = (Dict){0}; }

bool ints_has(const int *v, int n, int x) {
    for (int i = 0; i < n; i++) if (v[i] == x) return true;
    return false;
}
bool ints_eq(const int *a, int na, const int *b, int nb) { return na == nb && (!na || !memcmp(a, b, (size_t)na * sizeof *a)); }
void set_str(char **p, const char *s) {
    char *n = s ? xstrdup(s) : NULL;
    after_frame(free, *p);
    *p = n;
}
typedef struct { void (*fn)(void *); void *o; } Old;
static Vec(Old) olds;
static int olds_at; // those before it are gone
static bool olds_posted;
static void olds_free(void *user) {
    (void)user;
    olds_posted = false;
    double until = now_s() + .002; // a whole account may lie here
    while (olds_at < olds.n && (olds_at & 63 || now_s() < until)) { Old x = olds.v[olds_at++]; x.fn(x.o); }
    if (olds_at < olds.n) { olds_posted = true; loop_post(olds_free, NULL); }
    else { vec_free(&olds); olds_at = 0; }
}
void after_frame(void (*fn)(void *), void *o) {
    if (!o) return;
    vec_push(&olds, ((Old){fn, o}));
    if (!olds_posted) { olds_posted = true; loop_post(olds_free, NULL); }
}

// ── Telling the interface ───────────────────────────────────────
void mail_on_change(ChangeFn fn, void *user) { m.on_change = fn; m.change_user = user; }
void mail_on_new(NewMailFn fn, void *user) { m.on_new = fn; m.new_user = user; }
u64 mail_version(void) { return m.version; }
static void tell(void *user) {
    (void)user;
    u32 what = m.pending;
    m.pending = 0;
    m.posted = false;
    if (what && m.ready && m.on_change) m.on_change(what, m.change_user);
}
void touch(u32 what) {
    m.version++;
    m.pending |= what;
    if (!m.posted) { m.posted = true; loop_post(tell, NULL); }
}
void journal_all(void) { m.journal.n = 0; m.epoch++; }
static void journal(int id) {
    if (m.journal.n >= 8192) journal_all();
    vec_push(&m.journal, id);
}

// ── Accounts ────────────────────────────────────────────────────
static const u32 INKS[] = {0xFF2C5F93, 0xFFC8385A, 0xFF23806B, 0xFFB9791F, 0xFF7B4A8E, 0xFF50677F, 0xFFA94F35, 0xFF5E7A32};

int account_count(void) { return m.accounts.n; }
Account *account_at(int i) { return i >= 0 && i < m.accounts.n ? m.accounts.v[i] : NULL; }
Account *account_of(int id) {
    for (int i = 0; i < m.accounts.n; i++) if (m.accounts.v[i]->id == id) return m.accounts.v[i];
    return NULL;
}
Account *account_get(int id) { return account_of(id); }
static void identity_free(Identity *i);
static void identity_gone(void *p) { identity_free(p); free(p); }
static void identity_old(const Identity *i) { // the strings of one whose place another takes
    Identity *old = xmalloc(sizeof *old);
    *old = *i;
    after_frame(identity_gone, old);
}
static void identity_free(Identity *i) {
    free(i->id); free(i->name); free(i->email); free(i->signature_html);
    addrs_free(&i->reply_to); addrs_free(&i->bcc);
}
static void account_free(void *p) {
    Account *a = p;
    for (int i = 0; i < a->identities.n; i++) identity_free(&a->identities.v[i]);
    vec_free(&a->identities);
    free(a->name); free(a->email); free(a->error); free(a->unsaved); free(a);
}
Account *model_account(int id, const char *email) {
    Account *a = account_of(id);
    if (a) return a;
    a = xcalloc(1, sizeof *a);
    a->id = id;
    a->email = xstrdup(email);
    a->name = xstrdup(email);
    a->color = INKS[(id > 0 ? id - 1 : 0) % COUNT(INKS)];
    a->state = ACC_CONNECTING;
    vec_push(&m.accounts, a);
    m.order_dirty = true;
    touch(CH_ACCOUNTS);
    return a;
}
bool me_in_account(int account, const char *address) {
    if (!address || !*address) return false;
    Account *a = account_of(account);
    if (!a) return false;
    if (str_ieq(a->email, address)) return true;
    for (int i = 0; i < a->identities.n; i++) if (str_ieq(a->identities.v[i].email, address)) return true;
    // ana+shop@x.ge reaches ana@x.ge
    const char *plus = strchr(address, '+'), *at = strrchr(address, '@');
    if (plus && at && plus < at) {
        size_t n = (size_t)(plus - address);
        return !strncasecmp(a->email, address, n) && str_ieq(a->email + n, at);
    }
    return false;
}
bool is_mine(const char *address) {
    for (int i = 0; i < m.accounts.n; i++) if (me_in_account(m.accounts.v[i]->id, address)) return true;
    return false;
}
void account_probe(const char *email, const char *server, const char *user, const char *secret, bool token, SetupState *st) {
    if (!m.demo) { engine_probe(email, server, user, secret, token, st); return; }
    *st = (SetupState){.done = true};
    snprintf(st->text, sizeof st->text, tr("This is the demo mailbox, which never goes online. Start %s without --demo to add an account."), APP_NAME);
}
int account_add(const char *email, const char *name, const char *url, const char *user, const char *secret, bool token) {
    if (m.demo) return 0;
    int id = engine_add_account(email, name, url, user, secret, token);
    touch(CH_ACCOUNTS | CH_BOXES);
    return id;
}
static void email_gone(Email *e);
void account_remove(int id) {
    if (!account_of(id)) return;
    act_commit();
    act_reset();
    exports_account_gone(id);
    if (!account_of(id)->parent) outbox_account_gone(id); // what somebody no longer shares is not the person's doing: there nothing is thrown away
    if (!m.demo) engine_remove_account(id);
    for (int i = 1; i < m.n_em; i++) if (m.em[i] && m.em[i]->account == id) email_gone(m.em[i]);
    for (int i = 1; i < m.n_box; i++) if (m.box[i] && m.box[i]->account == id) box_drop(i);
    for (int i = cal_count(); i-- > 0;) if (cal_at(i)->account == id) model_calendar_gone(id, cal_at(i)->jid);
    for (int i = contact_count(); i-- > 0;) if (contact_at(i)->account == id) model_contact_gone(id, contact_at(i)->jid);
    for (int i = 0; i < m.accounts.n; i++)
        if (m.accounts.v[i]->id == id) { after_frame(account_free, m.accounts.v[i]); vec_del(&m.accounts, i); break; }
    m.order_dirty = true;
    journal_all();
    touch(CH_ACCOUNTS | CH_BOXES | CH_EMAILS | CH_CALENDAR | CH_CONTACTS);
}
void account_set(int id, const char *name, u32 color) {
    Account *a = account_of(id);
    if (!a) return;
    if (name) set_str(&a->name, name);
    a->color = color;
    if (!m.demo) engine_save_account(a);
    touch(CH_ACCOUNTS);
}
void account_save_identity(int id, const Identity *in) {
    Account *a = account_of(id);
    if (!a || !in) return;
    Identity c = {.id = in->id ? xstrdup(in->id) : NULL, .name = xstrdup(in->name), .email = xstrdup(in->email),
                  .signature_html = xstrdup(in->signature_html)};
    addrs_copy(&c.reply_to, &in->reply_to);
    addrs_copy(&c.bcc, &in->bcc);
    Identity *old = NULL;
    for (int i = 0; c.id && i < a->identities.n; i++) if (str_eq(a->identities.v[i].id, c.id)) old = &a->identities.v[i];
    Op *o = op_new(OP_PUT, id);
    o->kind = xstrdup("Identity");
    if (old) {
        op_id(o, &o->jids, &o->n, id, c.id);
        o->json = identity_to_json(&c, old);
        identity_old(old);
        *old = c;
    } else {
        o->temp = temp_next();
        o->json = identity_to_json(&c, NULL);
        free(c.id);
        c.id = temp_ref(o->temp);
        if (a->identities.n == a->identities.cap) { // grows into a new array: somebody may hold one of these
            Identity *was = a->identities.v;
            a->identities.cap = MAX(a->identities.cap * 2, 4);
            a->identities.v = xmalloc((size_t)a->identities.cap * sizeof *was);
            if (was) memcpy(a->identities.v, was, (size_t)a->identities.n * sizeof *was);
            after_frame(free, was);
        }
        vec_push(&a->identities, c);
    }
    send_op(o);
    model_changed(CH_ACCOUNTS);
}
void account_delete_identity(int account, const char *identity) {
    Account *a = account_of(account);
    if (!a || a->identities.n < 2) return; // one has to stay to write with
    for (int i = 0; i < a->identities.n; i++) {
        if (!str_eq(a->identities.v[i].id, identity)) continue;
        Op *o = op_new(OP_DEL, account);
        o->kind = xstrdup("Identity");
        op_id(o, &o->jids, &o->n, account, identity);
        send_op(o);
        identity_old(&a->identities.v[i]);
        vec_del(&a->identities, i);
        model_changed(CH_ACCOUNTS);
        return;
    }
}
void mail_sync_now(void) { if (!m.demo) engine_sync(); }
bool mail_online(void) { return m.demo || engine_online(); }
int mail_pending(void) { return m.demo ? demo_pending() : engine_pending(); }
bool engine_is_demo(void) { return m.demo; }

// ── Mailboxes ───────────────────────────────────────────────────
Mailbox *box_get(int id) { return id > 0 && id < m.n_box ? m.box[id] : NULL; }
Mailbox *box_role(int account, Role r) {
    for (int i = 1; i < m.n_box; i++) if (m.box[i] && m.box[i]->role == r && m.box[i]->account == account) return m.box[i];
    return NULL;
}
static void box_free(void *p) { Mailbox *b = p; free(b->jid); free(b->name); free(b); }
// id 0: the next free one; otherwise one that was given before and comes back
Mailbox *box_new(int id, int account, const char *jid) {
    if (!id) id = MAX(m.n_box, 1);
    if (id >= m.cap_box) {
        int cap = MAX(m.cap_box * 2, id + 32);
        m.box = xrealloc(m.box, (size_t)cap * sizeof *m.box);
        memset(m.box + m.cap_box, 0, (size_t)(cap - m.cap_box) * sizeof *m.box);
        m.cap_box = cap;
    }
    m.n_box = MAX(m.n_box, id + 1);
    Mailbox *b = xcalloc(1, sizeof *b);
    *b = (Mailbox){.id = id, .account = account, .jid = xstrdup(jid), .name = xstrdup(""), .may_rename = true, .may_delete = true, .may_add = true,
                   .subscribed = true, .may_remove = true, .may_seen = true, .may_keywords = true, .may_child = true};
    m.box[id] = b;
    dict_set(&m.by_box, jid_hash(account, b->jid), id);
    m.order_dirty = true;
    return b;
}
void box_drop(int id) {
    Mailbox *b = box_get(id);
    if (!b) return;
    dict_set(&m.by_box, jid_hash(b->account, b->jid), 0);
    m.box[id] = NULL;
    after_frame(box_free, b);
    m.order_dirty = true;
}
bool box_ready(const Mailbox *b) { return b && *b->jid != '#'; }
static void box_remembered(Mailbox *b, bool role);
static const char *const ROLE_REF[] = {[ROLE_INBOX] = "#inbox", [ROLE_ARCHIVE] = "#archive", [ROLE_DRAFTS] = "#drafts", [ROLE_SENT] = "#sent", [ROLE_TRASH] = "#trash",
                                       [ROLE_JUNK] = "#junk", [ROLE_SNOOZED] = "#snoozed", [ROLE_SCHEDULED] = "#scheduled", [ROLE_TEMPLATES] = "#templates"};
int model_box_id(int account, const char *jid) {
    int id = dict_get(&m.by_box, jid_hash(account, jid));
    // After a start, letters may lie in a mailbox by role that is still to be made
    for (int r = ROLE_INBOX; !id && jid && *jid == '#' && r < COUNT(ROLE_REF); r++) if (str_eq(jid, ROLE_REF[r])) id = box_for_role(account, (Role)r);
    return id;
}
Mailbox *model_box(int account, const char *jid) {
    Mailbox *b = box_get(model_box_id(account, jid));
    if (!b) { b = box_new(0, account, jid); box_remembered(b, false); }
    m.order_dirty = true;
    return b;
}
void model_box_gone(int account, const char *jid) {
    int id = model_box_id(account, jid);
    if (!id) return;
    box_drop(id);
    for (int i = 1; i < m.n_box; i++) if (m.box[i] && m.box[i]->parent == id) m.box[i]->parent = 0;
    for (int i = 1; i < m.n_em; i++) {
        Email *e = m.em[i];
        if (!e || !ints_has(e->boxes.v, e->boxes.n, id)) continue;
        for (int k = e->boxes.n; k-- > 0;) if (e->boxes.v[k] == id) vec_del(&e->boxes, k);
        if (email_live(i)) email_end(e, false);
    }
    touch(CH_BOXES | CH_EMAILS);
}
// Both name the same mailbox: ours, made here, and the one the server then told of
static void box_merge(int from, int into) {
    for (int i = 1; i < m.n_em; i++) {
        Email *e = m.em[i];
        if (!e || !email_in(e, from)) continue;
        for (int k = e->boxes.n; k-- > 0;)
            if (e->boxes.v[k] == from) { if (!into || email_in(e, into)) vec_del(&e->boxes, k); else e->boxes.v[k] = into; }
        if (email_live(i)) email_end(e, false);
    }
    for (int i = 1; i < m.n_box; i++) if (m.box[i] && m.box[i]->parent == from) m.box[i]->parent = into;
    act_rename_box(from, into);
    box_drop(from);
}
void model_box_made(int temp, const char *jid) {
    char ref[16];
    snprintf(ref, sizeof ref, "#%d", temp);
    Mailbox *b = NULL;
    for (int i = 1; i < m.n_box && !b; i++) if (m.box[i] && str_eq(m.box[i]->jid, ref)) b = m.box[i];
    if (!b || !jid || !*jid) return;
    int twin = model_box_id(b->account, jid);
    if (twin && twin != b->id) box_merge(twin, b->id); // the sync was faster than the answer
    dict_set(&m.by_box, jid_hash(b->account, b->jid), 0);
    set_str(&b->jid, jid);
    dict_set(&m.by_box, jid_hash(b->account, jid), b->id);
    keep(KEEP_BOXES);
    touch(CH_BOXES);
}

static int role_rank(Role r) {
    static const u8 rank[] = {[ROLE_INBOX] = 1, [ROLE_SNOOZED] = 2, [ROLE_DRAFTS] = 3, [ROLE_SCHEDULED] = 4, [ROLE_SENT] = 5, [ROLE_ARCHIVE] = 6,
                              [ROLE_JUNK] = 7, [ROLE_TRASH] = 8, [ROLE_TEMPLATES] = 9, [ROLE_NONE] = 100};
    return (unsigned)r < sizeof rank ? rank[r] : 100;
}
static int name_cmp(const char *a, const char *b) {
    const char *ae = a + strlen(a), *be = b + strlen(b);
    while (a < ae && b < be) {
        u32 x = cp_lower(utf8_next(&a, ae)), y = cp_lower(utf8_next(&b, be));
        if (x != y) return x < y ? -1 : 1;
    }
    return (a < ae) - (b < be);
}
static int box_cmp(const void *pa, const void *pb) {
    const Mailbox *a = m.box[*(const int *)pa], *b = m.box[*(const int *)pb];
    int d = role_rank(a->role) - role_rank(b->role);
    if (!d) d = (a->sort > b->sort) - (a->sort < b->sort);
    if (!d) d = name_cmp(a->name, b->name);
    return d ? d : a->id - b->id;
}
static void box_children(int account, int parent, int depth, u8 *done) {
    Ints c = {0};
    for (int i = 1; i < m.n_box; i++) {
        Mailbox *b = m.box[i];
        if (!b || done[i] || b->account != account) continue;
        Mailbox *p = box_get(b->parent);
        int up = p && p->account == account && p != b ? b->parent : 0;
        if (up == parent) vec_push(&c, i);
    }
    if (c.n) qsort(c.v, (size_t)c.n, sizeof(int), box_cmp);
    for (int i = 0; i < c.n; i++) done[c.v[i]] = 1;
    for (int i = 0; i < c.n; i++) {
        vec_push(&m.box_order, c.v[i]);
        if (depth < 32) box_children(account, c.v[i], depth + 1, done);
    }
    vec_free(&c);
}
static void box_sort(void) {
    if (!m.order_dirty) return;
    m.order_dirty = false;
    m.box_order.n = 0;
    u8 *done = xcalloc((size_t)m.n_box + 1, 1);
    for (int a = 0; a < m.accounts.n; a++) {
        int account = m.accounts.v[a]->id;
        box_children(account, 0, 0, done);
        // Mailboxes whose parents form a circle, or lie too deep, still have to show
        for (int i = 1; i < m.n_box; i++)
            if (m.box[i] && !done[i] && m.box[i]->account == account) { done[i] = 1; vec_push(&m.box_order, i); }
    }
    free(done);
}
int box_count(void) { box_sort(); return m.box_order.n; }
Mailbox *box_at(int i) { box_sort(); return i >= 0 && i < m.box_order.n ? m.box[m.box_order.v[i]] : NULL; }

static void *kbox_get(int id) { return box_get(id); }
static void *kbox_copy(const void *p) {
    const Mailbox *b = p;
    Mailbox *c = xmalloc(sizeof *c);
    *c = *b;
    c->jid = xstrdup(b->jid);
    c->name = xstrdup(b->name);
    return c;
}
static const char *box_ref(int id, int account) { Mailbox *b = box_get(id); return b && b->account == account ? b->jid : NULL; }
static void kbox_put(int id, const void *from, const void *to) {
    (void)from;
    const Mailbox *t = to;
    Mailbox *b = box_get(id);
    if (!t) {
        if (!b) return;
        Op *o = op_new(OP_BOX_DEL, b->account);
        op_id(o, &o->jids, &o->n, b->account, b->jid);
        send_op(o);
        box_drop(id);
    } else if (!b) {
        Op *o = op_new(OP_BOX_NEW, t->account);
        o->temp = act_restoring ? 0 : temp_next();
        char *ref = act_restoring ? xstrdup(t->jid) : temp_ref(o->temp);
        b = box_new(id, t->account, ref);
        free(ref);
        set_str(&b->name, t->name);
        b->parent = t->parent; b->role = t->role; b->sort = t->sort; b->color = t->color;
        b->favorite = t->favorite; b->collapsed = t->collapsed; b->unread = t->unread; b->total = t->total;
        o->name = xstrdup(t->name);
        if (box_ref(t->parent, t->account)) o->parent = xstrdup(box_ref(t->parent, t->account));
        send_op(o);
    } else {
        JW w = {0};
        jw_obj(&w);
        bool any = false;
        if (!str_eq(b->name, t->name)) { jw_kstr(&w, "name", t->name); any = true; }
        if (b->parent != t->parent) {
            jw_key(&w, "parentId");
            if (box_ref(t->parent, b->account)) jw_str(&w, box_ref(t->parent, b->account)); else jw_null(&w);
            any = true;
        }
        if (b->sort != t->sort) { jw_kint(&w, "sortOrder", MAX(t->sort, 0)); any = true; }
        jw_end_obj(&w);
        set_str(&b->name, t->name);
        b->parent = t->parent; b->sort = t->sort; b->favorite = t->favorite; b->collapsed = t->collapsed; b->color = t->color;
        if (any) {
            Op *o = op_new(OP_BOX_SET, b->account);
            op_id(o, &o->jids, &o->n, b->account, b->jid);
            o->json = w.b.p;
            send_op(o);
        } else buf_free(&w.b);
    }
    m.order_dirty = true;
    keep(KEEP_BOXES);
    touch(CH_BOXES);
}
const KindInfo kind_box = {kbox_get, kbox_copy, box_free, kbox_put};

static int box_make(int account, const char *name, int parent, Role role) {
    int id = MAX(m.n_box, 1), sort = 0;
    for (int i = 1; i < m.n_box; i++)
        if (m.box[i] && m.box[i]->account == account && m.box[i]->parent == parent && m.box[i]->role == ROLE_NONE) sort = MAX(sort, m.box[i]->sort);
    char none[1] = "", *copy = xstrdup(name);
    Mailbox b = {.id = id, .account = account, .jid = none, .name = copy, .parent = parent, .role = role, .sort = sort, .subscribed = true};
    change(K_BOX, id, &b);
    free(copy);
    return id;
}
int box_create(int account, const char *name, int parent) {
    if (!account_of(account) || !name || !*name) return 0;
    Mailbox *p = box_get(parent);
    act_begin();
    int id = box_make(account, name, p && p->account == account ? parent : 0, ROLE_NONE);
    act_end(tr("Created the mailbox %s"), name);
    return id;
}
int box_for_role(int account, Role r) {
    Mailbox *b = box_role(account, r);
    if (b) return b->id;
    static const char *const NAME[] = {[ROLE_INBOX] = "Inbox", [ROLE_ARCHIVE] = "Archive", [ROLE_DRAFTS] = "Drafts", [ROLE_SENT] = "Sent", [ROLE_TRASH] = "Trash",
                                       [ROLE_JUNK] = "Spam", [ROLE_SNOOZED] = "Snoozed", [ROLE_SCHEDULED] = "Scheduled", [ROLE_TEMPLATES] = "Templates"};
    // The engine makes it on the server when something is put into it. No trace in the
    // undo history: taking back an archive should not take back the mailbox
    b = box_new(0, account, ROLE_REF[r]);
    set_str(&b->name, NAME[r]);
    b->role = r;
    touch(CH_BOXES);
    return b->id;
}
void box_rename(int id, const char *name) {
    Mailbox *b = box_get(id);
    if (!b || !name || !*name || str_eq(b->name, name)) return;
    Mailbox t = *b;
    char *copy = xstrdup(name);
    t.name = copy;
    act_begin();
    change(K_BOX, id, &t);
    act_end(tr("Renamed the mailbox to %s"), copy);
    free(copy);
}
static bool box_below(int id, int under) {
    for (int k = 0; id && k < 64; k++) {
        if (id == under) return true;
        Mailbox *b = box_get(id);
        id = b ? b->parent : 0;
    }
    return false;
}
void box_move(int id, int parent, int sort) {
    Mailbox *b = box_get(id), *p = box_get(parent);
    if (!b || (parent && (!p || p->account != b->account || box_below(parent, id)))) return;
    act_begin();
    // The brothers after it make room
    for (int i = 1; i < m.n_box; i++) {
        Mailbox *o = m.box[i];
        if (!o || i == id || o->account != b->account || o->parent != parent || o->role != ROLE_NONE || o->sort < sort) continue;
        Mailbox t = *o;
        t.sort++;
        change(K_BOX, i, &t);
    }
    Mailbox t = *b;
    t.parent = parent;
    t.sort = sort;
    change(K_BOX, id, &t);
    act_end(tr("Moved the mailbox %s"), b->name);
}
// The brothers keep their numbers where these say the order already: each one that changes goes to the server. New
// numbers leave room, so that the next move needs only one
void box_place(int id, int parent, int before) {
    enum { STEP = 10 };
    Mailbox *b = box_get(id), *p = box_get(parent);
    if (!b || b->role != ROLE_NONE || id == before || (parent && (!p || p->account != b->account || box_below(parent, id)))) return;
    Ints row = {0};
    for (int i = 1; i < m.n_box; i++) {
        Mailbox *o = m.box[i], *up = o ? box_get(o->parent) : NULL;
        if (o && o->role == ROLE_NONE && o->account == b->account && (up && up->account == o->account && up != o ? up->id : 0) == parent) vec_push(&row, i);
    }
    if (row.n) qsort(row.v, (size_t)row.n, sizeof(int), box_cmp);
    int was = -1, at = -1;
    for (int i = 0; i < row.n; i++) if (row.v[i] == id) was = i;
    if (was >= 0) vec_del(&row, was);
    for (int i = 0; i < row.n; i++) if (row.v[i] == before) at = i;
    if (!before) at = row.n;
    if (at < 0 || at == was) { vec_free(&row); return; } // no brother, or it stands there
    vec_push(&row, id);
    memmove(row.v + at + 1, row.v + at, (size_t)(row.n - 1 - at) * sizeof *row.v);
    row.v[at] = id;
    i64 *num = xmalloc((size_t)row.n * sizeof *num);
    for (int round = 0; round < 2; round++) { // the second one only when the numbers of the server leave no room above them
        for (int i = 0; i < row.n; i++) {
            bool last = i == row.n - 1;
            i64 low = i ? num[i - 1] : -1, own = MAX(box_get(row.v[i])->sort, 0), high = last ? INT32_MAX : MAX(box_get(row.v[i + 1])->sort, 0);
            bool kept = i && i - 1 != at && low == MAX(box_get(row.v[i - 1])->sort, 0); // the two stand as they stood
            if (round) num[i] = (i64)i * STEP;
            else if (i != at) num[i] = own > low || (kept && own == low) ? own : low + STEP;
            else num[i] = own > low && (last || own < high) ? own : !last && high - low > 1 ? low + (high - low) / 2 : i ? low + STEP : 0;
        }
        if (num[row.n - 1] <= INT32_MAX) break;
    }
    act_begin();
    for (int i = 0; i < row.n; i++) {
        Mailbox t = *box_get(row.v[i]);
        if (t.sort == num[i] && i != at) continue;
        t.sort = (int)num[i];
        t.parent = parent;
        change(K_BOX, row.v[i], &t);
    }
    act_end(tr("Moved the mailbox %s"), b->name);
    free(num);
    vec_free(&row);
}
void box_delete(int id) {
    Mailbox *b = box_get(id);
    if (!b || b->role == ROLE_INBOX) return;
    char *name = xstrdup(b->name);
    int account = b->account, parent = b->parent;
    act_begin();
    act_hold();
    Mailbox *trash = box_role(account, ROLE_TRASH);
    for (int i = 1; i < m.n_em; i++) {
        Email *e = m.em[i];
        if (!email_live(i) || !email_in(e, id)) continue;
        EState s = state_of(e);
        state_box(&s, id, false);
        if (!s.boxes.n && trash && trash->id != id) state_box(&s, trash->id, true);
        else if (!s.boxes.n) s.gone = true;
        change_email(e, &s);
        state_free(&s);
    }
    for (int i = 1; i < m.n_box; i++)
        if (m.box[i] && m.box[i]->parent == id) { Mailbox t = *m.box[i]; t.parent = parent; change(K_BOX, i, &t); }
    change(K_BOX, id, NULL);
    act_end(tr("Deleted the mailbox %s"), name);
    free(name);
}
void box_set(int id, bool favorite, bool collapsed, u32 color) {
    Mailbox *b = box_get(id);
    if (!b) return;
    b->favorite = favorite;
    b->collapsed = collapsed;
    b->color = color;
    keep(KEEP_BOXES);
    touch(CH_BOXES);
}
static Ints letters_in(int box) {
    Ints all = {0};
    for (int i = 1; i < m.n_em; i++) if (email_live(i) && email_in(m.em[i], box)) vec_push(&all, i);
    return all;
}
void box_empty(int id) {
    Mailbox *b = box_get(id);
    if (!b || (b->role != ROLE_TRASH && b->role != ROLE_JUNK)) return;
    Ints all = letters_in(id);
    act_destroy(all.v, all.n, id);
    vec_free(&all);
}
int box_doomed(int id) {
    Mailbox *b = box_get(id);
    if (!b) return 0;
    Ints all = letters_in(id);
    int stay = 0;
    for (int i = 0; i < all.n; i++) stay += m.em[all.v[i]]->boxes.n > 1;
    vec_free(&all);
    return MAX(b->total - stay, 0);
}
void box_mark_read(int id) {
    Ints all = {0};
    for (int i = 1; i < m.n_em; i++) {
        if (!email_live(i) || m.hot[i].flags & F_SEEN) continue;
        bool in = id > 0 ? email_in(m.em[i], id) : id == SMART_ALL_INBOXES ? m.hot[i].roles & ROLE_BIT(ROLE_INBOX) : false;
        if (in) vec_push(&all, i);
    }
    if (id < 0 && id != SMART_ALL_INBOXES) {
        Query q = {.box = id, .filter = FILT_UNREAD};
        const int *v;
        for (int i = 0, n = list_ids(&q, &v); i < n; i++) vec_push(&all, v[i]);
    }
    if (all.n) act_flag(all.v, all.n, F_SEEN, true);
    vec_free(&all);
}
const char *box_path(int id) {
    static char out[1024];
    const Mailbox *up[32];
    int n = 0;
    for (Mailbox *b = box_get(id); b && n < 32; b = box_get(b->parent)) up[n++] = b;
    size_t k = 0;
    out[0] = 0;
    while (n-- > 0 && k < sizeof out - 1) k += (size_t)snprintf(out + k, sizeof out - k, "%s%s", up[n]->name, n ? "/" : "");
    return out;
}

// What the server does not keep for us: favourites, folding, colours, and roles we gave out
static struct { u64 key; bool favorite, collapsed; u32 color; Role role; } *kept;
static int n_kept;
void boxes_load(const Json *j) {
    for (const Json *b = json_get(j, "boxes") ? json_get(j, "boxes")->child : NULL; b; b = b->next) {
        const char *made = json_str(b, "name"), *jid = json_str(b, "id"), *up = json_str(b, "parent"); // made here, the server has not answered yet
        int account = (int)json_int(b, "account", 0);
        if (made && jid && *jid == '#' && !dict_get(&m.by_box, jid_hash(account, jid))) {
            Mailbox *n = box_new(0, account, jid);
            set_str(&n->name, made);
            n->sort = (int)json_int(b, "sort", 0);
            int id = n->id, parent = up && *up ? model_box(account, up)->id : 0;
            box_get(id)->parent = parent;
        }
        kept = xrealloc(kept, (size_t)(n_kept + 1) * sizeof *kept);
        kept[n_kept].key = jid_hash((int)json_int(b, "account", 0), json_str(b, "id"));
        kept[n_kept].favorite = json_bool(b, "favorite", false);
        kept[n_kept].collapsed = json_bool(b, "collapsed", false);
        kept[n_kept].color = (u32)json_int(b, "color", 0);
        kept[n_kept++].role = (Role)CLAMP(json_int(b, "role", 0), 0, ROLE_TEMPLATES);
    }
}
void boxes_save(JW *w) {
    jw_key(w, "boxes");
    jw_arr(w);
    for (int i = 1; i < m.n_box; i++) {
        Mailbox *b = m.box[i];
        bool ours = b && (b->role == ROLE_SNOOZED || b->role == ROLE_SCHEDULED || b->role == ROLE_TEMPLATES);
        bool made = b && *b->jid == '#' && b->jid[1] >= '0' && b->jid[1] <= '9';
        if (!b || (!b->favorite && !b->collapsed && !b->color && !ours && !made)) continue;
        jw_obj(w);
        jw_kint(w, "account", b->account); jw_kstr(w, "id", b->jid); jw_kbool(w, "favorite", b->favorite);
        jw_kbool(w, "collapsed", b->collapsed); jw_kint(w, "color", b->color); jw_kint(w, "role", ours ? (i64)b->role : 0);
        if (made) { jw_kstr(w, "name", b->name); jw_kint(w, "sort", b->sort); jw_kstr(w, "parent", box_get(b->parent) ? box_get(b->parent)->jid : ""); }
        jw_end_obj(w);
    }
    jw_end_arr(w);
}
static void box_remembered(Mailbox *b, bool role) {
    u64 key = jid_hash(b->account, b->jid);
    for (int i = 0; i < n_kept; i++) {
        if (kept[i].key != key) continue;
        if (role) { if (b->role == ROLE_NONE) b->role = kept[i].role; }
        else { b->favorite = kept[i].favorite; b->collapsed = kept[i].collapsed; b->color = kept[i].color; }
    }
}

// ── Emails ──────────────────────────────────────────────────────
bool email_live(int id) { return id > 0 && id < m.n_em && m.hot[id].bits & H_LIVE; }
Email *email_get(int id) { return email_live(id) ? m.em[id] : NULL; }
int email_find(int account, const char *jid) {
    const Email *e = jid ? model_find(account, jid) : NULL;
    return e && email_live(e->id) ? e->id : 0;
}
bool email_in(const Email *e, int box) { return ints_has(e->boxes.v, e->boxes.n, box); }
bool email_in_role(const Email *e, Role r) { return m.hot[e->id].roles & ROLE_BIT(r); }
bool email_local(const Email *e) { return *e->jid == '#' || str_starts(e->jid, "out:"); }
Email *model_find(int account, const char *jid) {
    int id = dict_get(&m.by_jid, jid_hash(account, jid));
    return id ? m.em[id] : NULL;
}

static void thread_add(int t, int id) {
    TNode *n = &m.th[t];
    int at = n->n;
    if (!n->n) { n->n = 1; if (n->cap) n->e.v[0] = id; else n->e.one = id; return; }
    if (n->n + 1 > n->cap) {
        int cap = MAX(4, n->cap * 2), *v = xmalloc((size_t)cap * sizeof *v);
        memcpy(v, thread_ids(n), (size_t)n->n * sizeof *v);
        if (n->cap) free(n->e.v);
        n->e.v = v;
        n->cap = cap;
    }
    while (at > 0) {
        const Email *o = m.em[n->e.v[at - 1]], *e = m.em[id];
        if (o->date < e->date || (o->date == e->date && o->id < e->id)) break;
        n->e.v[at] = n->e.v[at - 1];
        at--;
    }
    n->e.v[at] = id;
    n->n++;
}
static void thread_del(int t, int id) {
    TNode *n = &m.th[t];
    int *v = n->cap ? n->e.v : &n->e.one;
    for (int i = 0; i < n->n; i++)
        if (v[i] == id) { memmove(v + i, v + i + 1, (size_t)(n->n - i - 1) * sizeof *v); n->n--; return; }
}
static u32 thread_flags(const int *v, int n, bool hidden_too) {
    u32 or = 0, and = F_SEEN;
    int k = 0;
    for (int i = 0; i < n; i++) {
        const Hot *h = &m.hot[v[i]];
        if (!(h->bits & H_LIVE) || (!hidden_too && hidden_away(h->roles))) continue;
        or |= h->flags;
        and &= h->flags | (h->flags & F_DRAFT ? F_SEEN : 0); // your own draft is not news
        k++;
    }
    return k ? (or & ~(u32)F_SEEN) | and : 0;
}
static void thread_refresh(int t) {
    TNode *n = &m.th[t];
    n->flags = thread_flags(thread_ids(n), n->n, false);
    if (!n->flags) n->flags = thread_flags(thread_ids(n), n->n, true);
    n->stamp = 0;
}
static int thread_new(int account, u64 hash) {
    if (m.n_th + 1 >= m.cap_th) {
        m.cap_th = MAX(m.cap_th * 2, 256);
        m.th = xrealloc(m.th, (size_t)m.cap_th * sizeof *m.th);
    }
    if (!m.n_th) m.th[m.n_th++] = (TNode){0};
    m.th[m.n_th] = (TNode){.account = account, .hash = hash};
    dict_set(&m.by_thread, hash, m.n_th);
    return m.n_th++;
}
Email *email_new(int account, const char *jid, const char *thread_jid) {
    if (m.n_em + 1 >= m.cap_em) {
        m.cap_em = MAX(m.cap_em * 2, 256);
        m.em = xrealloc(m.em, (size_t)m.cap_em * sizeof *m.em);
        m.hot = xrealloc(m.hot, (size_t)m.cap_em * sizeof *m.hot);
    }
    if (!m.n_em) { m.em[0] = NULL; m.hot[0] = (Hot){0}; m.n_em = 1; }
    Email *e = xcalloc(1, sizeof *e);
    e->id = m.n_em;
    e->account = account;
    e->jid = xstrdup(jid);
    m.em[m.n_em] = e;
    m.hot[m.n_em++] = (Hot){.account = (u16)account};
    dict_set(&m.by_jid, jid_hash(account, jid), e->id);
    u64 th = jid_hash(account + 0x10000, thread_jid ? thread_jid : jid);
    int t = dict_get(&m.by_thread, th);
    e->thread = t ? t : thread_new(account, th);
    return e;
}
Email *model_email(int account, const char *jid, const char *thread_jid) {
    Email *e = model_find(account, jid);
    if (!e) return email_new(account, jid, thread_jid);
    if (!thread_jid) return e;
    u64 th = jid_hash(account + 0x10000, thread_jid);
    int t = dict_get(&m.by_thread, th);
    TNode *own = &m.th[e->thread];
    if (!t && own->n == 1 && thread_ids(own)[0] == e->id) { // alone in its conversation, which only gets its real name: whoever has it open keeps it
        dict_set(&m.by_thread, own->hash, 0);
        own->hash = th;
        dict_set(&m.by_thread, th, e->thread);
        return e;
    }
    if (!t) t = thread_new(account, th);
    if (t != e->thread) {
        thread_del(e->thread, e->id);
        thread_refresh(e->thread);
        journal(-e->thread);
        e->thread = t;
        if (email_live(e->id)) { thread_add(t, e->id); thread_refresh(t); journal(e->id); }
    }
    return e;
}
void email_clear(Email *e) {
    vec_free(&e->boxes); vec_free(&e->labels);
    addrs_free(&e->from); addrs_free(&e->to); addrs_free(&e->cc); addrs_free(&e->bcc); addrs_free(&e->reply_to);
    for (int i = 0; i < e->files.n; i++) {
        Attachment *f = &e->files.v[i];
        free(f->part); free(f->blob); free(f->name); free(f->type); free(f->cid);
    }
    vec_free(&e->files);
    char *all[] = {e->jid, e->subject, e->preview, e->message_id, e->in_reply_to, e->references, e->html, e->text, e->headers, e->list_unsub,
                   e->list_unsub_post, e->list_id};
    for (int i = 0; i < COUNT(all); i++) free(all[i]);
}
void email_free(Email *e) { if (e) { email_clear(e); free(e); } }
void email_old(void *e) { email_free(e); }
static void count(const Email *e, int by) {
    bool unread = !(e->flags & (F_SEEN | F_DRAFT));
    for (int i = 0; i < e->boxes.n; i++) {
        Mailbox *b = box_get(e->boxes.v[i]);
        if (!b) continue;
        b->total = MAX(b->total + by, 0);
        if (unread) b->unread = MAX(b->unread + by, 0);
    }
}
static void heat(const Email *e) { // the hot copy
    Hot *h = &m.hot[e->id];
    smart_track(e->id, -1);
    i64 date = e->date;
    if (e->snooze_until > date && e->snooze_until <= clock_now()) date = e->snooze_until; // it came back then
    h->date = (u32)CLAMP(date, 0, 0xFFFFFFFFll);
    h->flags = e->flags;
    h->size = (u32)MIN(e->size, 0xFFFFFFFFu);
    h->thread = e->thread;
    h->account = (u16)e->account;
    h->nbox = (u16)MIN(e->boxes.n, 0xFFFF);
    h->box[0] = e->boxes.n > 0 ? e->boxes.v[0] : 0;
    h->box[1] = e->boxes.n > 1 ? e->boxes.v[1] : 0;
    h->roles = 0;
    for (int i = 0; i < e->boxes.n; i++) { Mailbox *b = box_get(e->boxes.v[i]); if (b) h->roles |= (u16)ROLE_BIT(b->role); }
    smart_track(e->id, 1);
}
static void warm(const Email *e) { // who it is for: changes only with the identities
    Hot *h = &m.hot[e->id];
    h->bits &= H_LIVE;
    for (int i = 0; i < e->to.n && !(h->bits & H_TO_ME); i++) if (me_in_account(e->account, e->to.v[i].email)) h->bits |= H_TO_ME;
    for (int i = 0; i < e->cc.n && !(h->bits & H_TO_ME); i++) if (me_in_account(e->account, e->cc.v[i].email)) h->bits |= H_TO_ME;
    if (e->from.n && me_in_account(e->account, e->from.v[0].email)) h->bits |= H_MINE;
}
void email_begin(Email *e, bool local) { if ((local || m.demo) && email_live(e->id)) count(e, -1); }
void email_end(Email *e, bool local) {
    heat(e);
    if ((local || m.demo) && email_live(e->id)) count(e, 1);
    thread_refresh(e->thread);
    journal(e->id);
    touch(CH_EMAILS | CH_BOXES);
}
void rehot_all(void) {
    smart_forget();
    for (int i = 1; i < m.n_em; i++) if (m.em[i]) { heat(m.em[i]); warm(m.em[i]); }
    for (int i = 1; i < m.n_th; i++) thread_refresh(i);
    journal_all();
}

// ── What letters turned out to be ───────────────────────────────
// The headers and the kinds of the parts say most of it. The rest is known once a letter has been opened: that is kept here
typedef enum { FOUND_OPEN = 1, FOUND_SEALED, FOUND_IN_TEXT, FOUND_HOLLOW } Found; // the last is a bit of its own, beside one of the others: nothing is to be seen in its HTML
typedef struct { int account; char *jid; Found found; } Opened;
static Vec(Opened) opened_letters;
static Dict opened_at; // place + 1
enum { OPENED_KEPT = 5000 }; // the oldest go first; a letter that is opened again comes back
static void opened_index(void) {
    dict_free(&opened_at);
    for (int i = 0; i < opened_letters.n; i++) dict_set(&opened_at, jid_hash(opened_letters.v[i].account, opened_letters.v[i].jid), i + 1);
}
static void opened_note(int account, const char *jid, Found f) {
    u64 h = jid_hash(account, jid);
    int at = dict_get(&opened_at, h);
    if (at) {
        Found *old = &opened_letters.v[at - 1].found;
        *old = f == FOUND_HOLLOW ? *old | f : (*old & FOUND_HOLLOW) | f;
        return;
    }
    if (opened_letters.n >= OPENED_KEPT) {
        int gone = OPENED_KEPT / 10;
        for (int i = 0; i < gone; i++) free(opened_letters.v[i].jid);
        memmove(opened_letters.v, opened_letters.v + gone, (size_t)(opened_letters.n - gone) * sizeof *opened_letters.v);
        opened_letters.n -= gone;
        opened_index();
    }
    vec_push(&opened_letters, ((Opened){account, xstrdup(jid), f}));
    dict_set(&opened_at, h, opened_letters.n);
}
static Found all_found(const Email *e) {
    int at = opened_letters.n ? dict_get(&opened_at, jid_hash(e->account, e->jid)) : 0;
    return at ? opened_letters.v[at - 1].found : 0;
}
static Found opened_found(const Email *e) { return all_found(e) & (FOUND_HOLLOW - 1); }
bool email_hollow(const Email *e) { return all_found(e) & FOUND_HOLLOW; }
static void opened_apply(Email *e) {
    Found f = opened_found(e);
    if (f > FOUND_OPEN) e->flags |= f == FOUND_SEALED ? F_ENCRYPTED : F_INSIDE;
}
static bool pgp_inside(const char *s) { return s && strstr(s, "-----BEGIN PGP MESSAGE-----"); } // lies in the text itself: no header says so
static bool seen_inside(const Email *e) {
    bool any = pgp_inside(e->text) || pgp_inside(e->html) || pgp_inside(e->preview);
    for (int i = 0; i < e->files.n && !any; i++) any = part_sealed(e->files.v[i].type, e->files.v[i].name);
    return any;
}
Sealed email_seal(const Email *e) {
    if (!e) return SEALED_NO;
    if (e->flags & (F_ENCRYPTED | F_INSIDE)) return SEALED_YES;
    if (e->flags & F_OPAQUE) return opened_found(e) == FOUND_OPEN ? SEALED_NO : SEALED_UNKNOWN; // its one file is the letter itself
    return seen_inside(e) ? SEALED_YES : SEALED_NO;
}
static void opened_as(Email *e, Found f) {
    u32 old = e->flags;
    opened_note(e->account, e->jid, f);
    opened_apply(e);
    keep(KEEP_SEALS);
    if (e->flags == old) return;
    u32 now = e->flags;
    e->flags = old;
    email_begin(e, false);
    e->flags = now;
    email_end(e, false);
}
void email_seal_found(int id, bool sealed) {
    Email *e = email_get(id);
    if (e && (sealed ? !(e->flags & F_ENCRYPTED) : email_seal(e) == SEALED_UNKNOWN)) opened_as(e, sealed ? FOUND_SEALED : FOUND_OPEN);
}
void email_hollow_found(int id) {
    Email *e = email_get(id);
    if (!e || e->body != BODY_READY || !e->html || !words_in(e->text)) return;
    opened_note(e->account, e->jid, FOUND_HOLLOW);
    keep(KEEP_SEALS);
    if (email_settle(e)) touch(CH_EMAILS);
    search_index(e);
    touch(CH_BODY);
}
void seals_save(JW *w) {
    jw_key(w, "letters");
    jw_arr(w);
    for (int i = 0; i < opened_letters.n; i++) {
        const Opened *o = &opened_letters.v[i];
        if (!account_of(o->account)) continue;
        jw_obj(w); jw_kint(w, "account", o->account); jw_kstr(w, "id", o->jid); jw_kint(w, "found", o->found); jw_end_obj(w);
    }
    jw_end_arr(w);
}
void seals_load(const Json *j) {
    for (const Json *b = json_get(j, "letters") ? json_get(j, "letters")->child : NULL; b; b = b->next) {
        i64 f = json_int(b, "found", 0);
        int account = (int)json_int(b, "account", 0);
        const char *jid = json_str(b, "id");
        if (jid && *jid && f >= FOUND_OPEN && f <= (FOUND_HOLLOW | FOUND_IN_TEXT) && !dict_get(&opened_at, jid_hash(account, jid))) opened_note(account, jid, (Found)f);
    }
    for (int i = 1; i < m.n_em; i++) if (m.em[i] && email_live(i)) { u32 old = m.em[i]->flags; opened_apply(m.em[i]); if (old != m.em[i]->flags) email_end(m.em[i], false); }
}

static bool any_in(const char *low, const char *const *names, int n) {
    for (int i = 0; i < n; i++) if (strstr(low, names[i])) return true;
    return false;
}
// People, notices (sent by a machine because of something you did) or newsletters
void email_classify(Email *e) {
    static const char *const MACHINE[] = {"noreply", "no-reply", "no_reply", "donotreply", "do-not-reply", "notification", "notify", "alert", "automated",
                                          "mailer-daemon", "postmaster", "billing", "invoice", "receipt", "orders", "order-", "booking", "tickets", "tracking",
                                          "security", "verify", "account", "bounce", "calendar", "notice", "support+"};
    static const char *const LETTER[] = {"newsletter", "news@", "digest", "marketing", "offers", "promo", "weekly", "updates@"};
    e->flags &= ~(u32)(F_BULK | F_NOTICE);
    const char *from = e->from.n ? e->from.v[0].email : "";
    if (me_in_account(e->account, from)) return;
    char low[128]; // the part before the @, and the @
    int n = 0;
    for (const char *s = from; *s && n < (int)sizeof low - 1; s++) { low[n++] = (char)(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s); if (*s == '@') break; }
    low[n] = 0;
    bool machine = any_in(low, MACHINE, COUNT(MACHINE)), list = e->list_unsub || e->list_id, letter = any_in(low, LETTER, COUNT(LETTER));
    if (e->headers) {
        const char *a = str_ifind(e->headers, "\nauto-submitted:");
        machine |= a && !str_ifind(e->headers, "\nauto-submitted: no\r") && !str_ifind(e->headers, "\nauto-submitted: no\n");
        list |= str_ifind(e->headers, "\nprecedence: bulk") || str_ifind(e->headers, "\nprecedence: list");
    }
    if (machine && !letter) e->flags |= F_NOTICE;
    else if (!people_known(from) || e->list_unsub) e->flags |= list || letter ? F_BULK : 0;
}

void model_email_ready(Email *e, bool is_new) {
    bool live = email_live(e->id), quiet = false;
    opened_apply(e);
    const Account *lent = account_of(e->account);
    if (lent && lent->parent) e->flags &= ~(u32)F_MDN_ASKED, set_str(&e->list_unsub, NULL); // a receipt, or leaving a list, is for whom it was sent to
    if (!e->subject) e->subject = xstrdup("");
    if (!e->preview) e->preview = xstrdup("");
    if (!live && e->flags & F_DRAFT && !email_local(e) && drafts_adopt(e)) return;
    if (!live && act_gone(e->id)) return; // the server speaks of it once more: it stays out of sight, unless the person takes that back
    if (e->body == BODY_READY) email_settle(e);
    email_classify(e);
    const char *from = e->from.n ? e->from.v[0].email : "";
    if (!live) {
        m.hot[e->id].bits = H_LIVE; // the empty copy counts until heat() replaces it
        smart_track(e->id, 1);
        thread_add(e->thread, e->id);
        if (e->from.n && !(e->flags & F_DRAFT) && !email_local(e) && me_in_account(e->account, from)) people_sent(e);
    } else if (m.hot[e->id].date != (u32)e->date) {
        thread_del(e->thread, e->id);
        thread_add(e->thread, e->id);
    }
    warm(e);
    if (live && m.demo) email_begin(e, false);
    email_end(e, false);
    search_index(e);
    times_email(e);
    if (!live) outbox_arrived(e), imports_arrived(e);
    if (!is_new) return;
    // Blocked senders go to spam, muted conversations straight to the archive. In what somebody shares with us nothing is moved
    // by itself: it would be moved for them too
    Account *a = account_of(e->account);
    bool ours = !a || !a->parent;
    if (ours && is_blocked(from) && !(m.hot[e->id].roles & HIDDEN_ROLES)) {
        EState s = state_of(e);
        s.boxes.n = 0;
        state_box(&s, box_for_role(e->account, ROLE_JUNK), true);
        s.flags |= F_JUNK;
        change_email(e, &s);
        state_free(&s);
        quiet = true;
    } else {
        const TNode *t = &m.th[e->thread];
        for (int i = 0; i < t->n && !quiet; i++) quiet = m.hot[thread_ids(t)[i]].flags & F_MUTED;
        Mailbox *in = box_role(e->account, ROLE_INBOX);
        if (!ours) quiet |= is_blocked(from);
        else if (quiet) {
            EState s = state_of(e);
            s.flags |= F_MUTED;
            if (in && email_in(e, in->id)) {
                state_box(&s, in->id, false);
                state_box(&s, box_for_role(e->account, ROLE_ARCHIVE), true);
            }
            change_email(e, &s);
            state_free(&s);
        }
    }
    if (!quiet && m.on_new && m.ready && !(e->flags & F_SEEN) && email_in_role(e, ROLE_INBOX)) m.on_new(e, m.new_user);
}
static void email_gone(Email *e) {
    int id = e->id;
    if (email_live(id)) {
        email_begin(e, false);
        smart_track(id, -1);
        m.hot[id].bits = 0;
        thread_del(e->thread, id);
        thread_refresh(e->thread);
        journal(id);
        journal(-e->thread);
        touch(CH_EMAILS | CH_BOXES);
    }
    dict_set(&m.by_jid, jid_hash(e->account, e->jid), 0);
    m.hot[id].bits = 0;
    // The row may still be on the screen for this turn; its place stays empty for good
    after_frame(email_old, e);
    m.em[id] = NULL;
    email_told(id, false);
}
void model_email_gone(int account, const char *jid) {
    Email *e = model_find(account, jid);
    if (e) imports_gone(e);
    if (e && email_live(e->id) && !drafts_keep(e)) email_gone(e);
}
void email_drop(Email *e) { email_gone(e); }
void email_thread(Email *e, int thread) { if (!email_live(e->id) && thread > 0 && thread < m.n_th) e->thread = thread; }
// Out of sight but not freed: an undo may bring it back
void email_hide(Email *e, bool hide) {
    if (hide == !email_live(e->id)) return;
    if (hide) {
        email_begin(e, true);
        smart_track(e->id, -1);
        m.hot[e->id].bits &= (u8)~H_LIVE;
        thread_del(e->thread, e->id);
    } else {
        m.hot[e->id].bits |= H_LIVE;
        smart_track(e->id, 1);
        thread_add(e->thread, e->id);
        heat(e);
        count(e, 1);
    }
    thread_refresh(e->thread);
    journal(e->id);
    journal(-e->thread);
    touch(CH_EMAILS | CH_BOXES);
}
void email_purge(int id) { if (id > 0 && id < m.n_em && m.em[id] && !email_live(id)) email_gone(m.em[id]); }
void email_jid(Email *e, const char *jid) {
    dict_set(&m.by_jid, jid_hash(e->account, e->jid), 0);
    set_str(&e->jid, jid);
    dict_set(&m.by_jid, jid_hash(e->account, jid), e->id);
}

void model_body(Email *e, BodyState state) {
    e->body = state;
    if (state == BODY_READY) {
        u32 old = e->flags;
        if (email_settle(e)) touch(CH_EMAILS);
        email_classify(e); // the headers may say more now
        if (old != e->flags) email_end(e, false);
        search_index(e);
        if (!(e->flags & (F_ENCRYPTED | F_INSIDE | F_OPAQUE)) && seen_inside(e)) opened_as(e, FOUND_IN_TEXT);
    }
    touch(CH_BODY);
    if (state != BODY_LOADING) email_told(e->id, state == BODY_READY);
}
Thread *thread_get(int id) {
    if (id <= 0 || id >= m.n_th || !m.th[id].n) return NULL;
    TNode *n = &m.th[id];
    u64 stamp = m.version * 31 + list_stamp() + 1;
    if (n->pub && n->stamp == stamp) return n->pub;
    n->stamp = stamp;
    if (!n->pub) { n->pub = xcalloc(1, sizeof *n->pub); n->pub->id = id; n->pub->account = n->account; }
    Thread *t = n->pub;
    const int *v = thread_ids(n);
    bool hidden = list_hidden_too();
    t->emails.n = 0;
    t->date = 0;
    if (n->n > t->emails.cap) { // a longer one, beside the old: a view may be walking along that
        after_frame(free, t->emails.v);
        t->emails.cap = MAX(n->n, 4);
        t->emails.v = xmalloc((size_t)t->emails.cap * sizeof *t->emails.v);
    }
    i64 newest = 0;
    // Letters in the trash or spam stay out of the conversation, unless that is where we look
    for (int pass = hidden; pass < 2 && !t->emails.n; pass++)
        for (int i = 0; i < n->n; i++) {
            const Hot *h = &m.hot[v[i]];
            bool shown = list_shows(v[i]);
            if (!pass && hidden_away(h->roles) && !shown) continue;
            vec_push(&t->emails, v[i]);
            newest = MAX(newest, (i64)h->date);
            if (shown) t->date = MAX(t->date, (i64)h->date);
        }
    if (!t->date) t->date = newest;
    t->flags = thread_flags(t->emails.v, t->emails.n, true);
    return t;
}

// ── Bodies and data ─────────────────────────────────────────────
void mail_want_body(int id) {
    Email *e = email_get(id);
    if (!e || e->body == BODY_READY || e->body == BODY_LOADING) return;
    if (m.demo || email_local(e)) { e->body = BODY_READY; touch(CH_BODY); return; }
    e->body = BODY_LOADING;
    engine_want_body(e);
}
typedef struct { int email, timer; void (*fn)(int email, bool ok, void *user); void *user; } Awaited;
static Vec(Awaited *) awaited;
static void awaited_end(Awaited *w, bool ok) {
    for (int i = 0; i < awaited.n; i++) if (awaited.v[i] == w) { vec_del(&awaited, i); break; }
    if (w->timer) loop_cancel(w->timer);
    w->fn(w->email, ok, w->user);
    free(w);
}
static void awaited_late(void *user) {
    Awaited *w = user;
    Email *e = email_get(w->email);
    w->timer = 0;
    if (e && e->body == BODY_LOADING) { e->body = BODY_FAILED; touch(CH_BODY); } // so that it can be asked for again. Should it come after all, it is taken
    awaited_end(w, false);
}
void email_told(int id, bool ok) {
    for (int i = 0; i < awaited.n;) if (awaited.v[i]->email == id) { awaited_end(awaited.v[i], ok); i = 0; } else i++;
}
void mail_when_here(int id, void (*fn)(int email, bool ok, void *user), void *user) {
    enum { PATIENCE = 6 }; // nobody expects a window to open for a key pressed a minute ago
    mail_want_body(id);
    const Email *e = email_get(id);
    if (!e || e->body == BODY_READY) { fn(id, e != NULL, user); return; }
    Awaited *w = xcalloc(1, sizeof *w);
    *w = (Awaited){id, loop_timer(PATIENCE, awaited_late, w), fn, user};
    vec_push(&awaited, w);
}
void mail_blob(int id, const char *blob, BlobFn fn, void *user) {
    Email *e = email_get(id);
    if (outbox_blob(blob, fn, user)) return;
    if (m.demo) { demo_blob(blob, fn, user); return; }
    if (!e || !blob) { fn(NULL, 0, tr("This letter is gone."), user); return; }
    blob = draft_file(id, blob);
    const Attachment *f = NULL;
    for (int i = 0; i < e->files.n; i++) if (str_eq(e->files.v[i].blob, blob)) f = &e->files.v[i];
    engine_blob(e->account, e->jid, blob, f && f->name ? f->name : "", f && f->type ? f->type : "application/octet-stream", fn, user);
}
bool mail_blob_begin(int id, const char *blob, const void **p, size_t *n) {
    const Email *e = email_get(id);
    if (!e || !blob) return false;
    return m.demo ? demo_blob_begin(blob, p, n) : engine_blob_begin(e->account, draft_file(id, blob), p, n);
}
void mail_blob_in(int account, int id, const OutFile *f, BlobFn fn, void *user) {
    const Email *e = email_get(id);
    if (!m.demo && f->blob && (*f->blob != '#' || str_starts(f->blob, "#kept/" KEPT_BACK)) && account && !(e && e->account == account)) engine_blob(account, NULL, f->blob, f->name ? f->name : "", f->type ? f->type : "application/octet-stream", fn, user);
    else mail_blob(id, f->blob, fn, user);
}
void mail_source(int id, BlobFn fn, void *user) {
    Email *e = email_get(id);
    if (!e) fn(NULL, 0, tr("This letter is gone."), user);
    else if (m.demo || email_local(e)) demo_source(e, fn, user);
    else engine_source(e->account, e->jid, fn, user);
}
void mail_remote(const char *url, BlobFn fn, void *user) {
    if (m.demo) demo_remote(url, fn, user);
    else engine_remote(url, fn, user);
}

// ── Labels ──────────────────────────────────────────────────────
int label_count(void) { return m.labels.n; }
Label *label_at(int i) { return i >= 0 && i < m.labels.n ? m.labels.v[i] : NULL; }
Label *label_get(int id) {
    for (int i = 0; i < m.labels.n; i++) if (m.labels.v[i]->id == id) return m.labels.v[i];
    return NULL;
}
static void *klabel_get(int id) { return label_get(id); }
static void *klabel_copy(const void *p) {
    const Label *l = p;
    Label *c = xmalloc(sizeof *c);
    *c = (Label){l->id, xstrdup(l->name), xstrdup(l->keyword), l->color};
    return c;
}
static void klabel_free(void *p) { Label *l = p; free(l->name); free(l->keyword); free(l); }
static void klabel_put(int id, const void *from, const void *to) {
    (void)from;
    int at = -1;
    for (int i = 0; i < m.labels.n; i++) if (m.labels.v[i]->id == id) at = i;
    if (at >= 0) after_frame(klabel_free, m.labels.v[at]);
    if (!to) { if (at >= 0) vec_del(&m.labels, at); }
    else {
        Label *c = klabel_copy(to);
        c->id = id;
        if (at < 0) {
            // In the order they were made, so that an undo puts it back where it was
            at = m.labels.n;
            while (at > 0 && m.labels.v[at - 1]->id > id) at--;
            vec_push(&m.labels, c);
            memmove(m.labels.v + at + 1, m.labels.v + at, (size_t)(m.labels.n - 1 - at) * sizeof *m.labels.v);
        }
        m.labels.v[at] = c;
    }
    lists_drop_search();
    keep(KEEP_LABELS);
    touch(CH_EMAILS | CH_SETTINGS);
}
const KindInfo kind_label = {klabel_get, klabel_copy, klabel_free, klabel_put};

static Label *label_by_keyword(const char *kw) {
    for (int i = 0; i < m.labels.n; i++) if (str_ieq(m.labels.v[i]->keyword, kw)) return m.labels.v[i];
    return NULL;
}
// A keyword is printable ASCII without ( ) { ] % * " \ and spaces; other names get a number
static void keyword_of(const char *name, int id, char out[64]) {
    int n = 0;
    bool plain = true;
    for (const char *s = name; *s; s++) {
        char c = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
        if ((u8)c >= 0x80) { plain = false; break; }
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) { if (n < 40) out[n++] = c; }
        else if (n && out[n - 1] != '-' && n < 40) out[n++] = '-';
    }
    while (n && out[n - 1] == '-') n--;
    out[n] = 0;
    if (!plain || !n) snprintf(out, 64, "label-%d", id);
    else if (label_by_keyword(out)) snprintf(out + n, (size_t)(64 - n), "-%d", id);
}
static int label_add(const char *name, const char *keyword, u32 color) {
    char kw[64];
    int id = ++m.next_label;
    if (keyword) snprintf(kw, sizeof kw, "%s", keyword);
    else keyword_of(name, id, kw);
    char *copy = xstrdup(name);
    Label l = {id, copy, kw, color ? color : INKS[(id - 1) % COUNT(INKS)]};
    change(K_LABEL, id, &l);
    free(copy);
    return id;
}
int label_for_keyword(const char *kw, const char *name, u32 color) {
    Label *l = label_by_keyword(kw);
    return l ? l->id : label_add(name && *name ? name : kw, kw, color);
}
int label_create(const char *name, u32 color) {
    if (!name || !*name) return 0;
    for (int i = 0; i < m.labels.n; i++) if (str_ieq(m.labels.v[i]->name, name)) return m.labels.v[i]->id;
    act_begin();
    int id = label_add(name, NULL, color);
    act_end(tr("Created the label %s"), name);
    return id;
}
void label_update(int id, const char *name, u32 color) {
    Label *l = label_get(id);
    if (!l) return;
    char *copy = xstrdup(name && *name ? name : l->name);
    Label t = {id, copy, l->keyword, color};
    act_begin();
    change(K_LABEL, id, &t);
    act_end(tr("Changed the label %s"), copy);
    free(copy);
}
void label_delete(int id) {
    Label *l = label_get(id);
    if (!l) return;
    char *name = xstrdup(l->name);
    act_begin();
    for (int i = 1; i < m.n_em; i++) {
        Email *e = m.em[i];
        if (!email_live(i) || !ints_has(e->labels.v, e->labels.n, id)) continue;
        EState s = state_of(e);
        for (int k = s.labels.n; k-- > 0;) if (s.labels.v[k] == id) vec_del(&s.labels, k);
        change_email(e, &s);
        state_free(&s);
    }
    change(K_LABEL, id, NULL);
    act_end(tr("Deleted the label %s"), name);
    free(name);
}
void labels_save(JW *w) {
    jw_kint(w, "next", m.next_label);
    jw_key(w, "labels");
    jw_arr(w);
    for (int i = 0; i < m.labels.n; i++) {
        Label *l = m.labels.v[i];
        jw_obj(w);
        jw_kint(w, "id", l->id); jw_kstr(w, "name", l->name); jw_kstr(w, "keyword", l->keyword); jw_kint(w, "color", l->color);
        jw_end_obj(w);
    }
    jw_end_arr(w);
}
// When the file is read late (it was locked), labels found on the server may have the
// numbers already: then these get others, and rules_load asks for the new ones
typedef struct { int was, is; } Moved;
static Vec(Moved) renumbered;
int label_renumbered(int id) {
    for (int i = 0; i < renumbered.n; i++) if (renumbered.v[i].was == id) return renumbered.v[i].is;
    return id;
}
void labels_load(const Json *j) {
    renumbered.n = 0;
    for (const Json *l = json_get(j, "labels") ? json_get(j, "labels")->child : NULL; l; l = l->next) {
        int id = (int)json_int(l, "id", 0), was = id;
        if (id <= 0 || !json_str(l, "name") || !json_str(l, "keyword")) continue;
        Label *same = label_by_keyword(json_str(l, "keyword"));
        if (same) { set_str(&same->name, json_str(l, "name")); same->color = (u32)json_int(l, "color", same->color); id = same->id; }
        else if (label_get(id)) id = MAX(m.next_label, (int)json_int(j, "next", 0)) + 1;
        if (id != was) vec_push(&renumbered, ((Moved){was, id}));
        if (same) continue;
        Label *c = xmalloc(sizeof *c);
        *c = (Label){id, xstrdup(json_str(l, "name")), xstrdup(json_str(l, "keyword")), (u32)json_int(l, "color", INKS[0])};
        vec_push(&m.labels, c);
        m.next_label = MAX(m.next_label, id);
    }
    m.next_label = MAX(m.next_label, (int)json_int(j, "next", 0));
}

// ── From the engine ─────────────────────────────────────────────
void model_keywords(Email *e, const char *const *kw, int n) {
    // What other programs set for themselves is no label
    static const char *const IGNORE[] = {"nonjunk", "notjunk", "junk", "old", "recent", "forwarded", "mdnsent", "redirected", "receipt-handled", "junkrecorded"};
    static const struct { const char *kw, *name; u32 color; } THUNDERBIRD[] = {
        {"$label1", "Important", 0xFFC8385A}, {"$label2", "Work", 0xFFB9791F}, {"$label3", "Personal", 0xFF23806B}, {"$label4", "To do", 0xFF2C5F93},
        {"$label5", "Later", 0xFF7B4A8E}};
    u32 synced = F_SEEN | F_STAR | F_ANSWERED | F_FORWARDED | F_DRAFT | F_JUNK | F_MUTED | F_PINNED | F_IMPORTANT, flags = 0;
    e->labels.n = 0;
    for (int i = 0; i < n; i++) {
        const char *k = kw[i];
        u32 f = k ? flag_of_kw(k) : 0;
        if (f || !k || !*k || str_starts(k, KW_SNOOZE)) { flags |= f; continue; }
        if (str_ieq(k, "$mdnsent")) { e->flags &= ~(u32)F_MDN_ASKED; continue; }
        Label *l = label_by_keyword(k);
        for (int t = 0; !l && t < COUNT(THUNDERBIRD); t++)
            if (str_ieq(k, THUNDERBIRD[t].kw)) l = label_get(label_add(THUNDERBIRD[t].name, k, THUNDERBIRD[t].color));
        bool skip = *k == '$';
        for (int t = 0; !skip && t < COUNT(IGNORE); t++) skip = str_ieq(k, IGNORE[t]);
        if (!l && !skip && m.labels.n < 200) {
            char name[64];
            snprintf(name, sizeof name, "%s", k);
            for (char *c = name; *c; c++) if (*c == '-' || *c == '_') *c = ' ';
            if (*name >= 'a' && *name <= 'z') *name -= 32;
            l = label_get(label_add(name, k, 0));
        }
        if (l && !ints_has(e->labels.v, e->labels.n, l->id)) vec_push(&e->labels, l->id);
    }
    e->flags = (e->flags & ~synced) | flags;
}
// Roles and identities feed the hot copies: a change there means all of them
static u64 roles_seen, faces_seen;
void model_changed(u32 what) {
    if (what & CH_SETTINGS && m.ready) rules_news();
    if (m.ready) outbox_check();
    if (what & CH_CONTACTS) { lists_names(); journal_all(); }
    if (what & CH_BOXES) {
        // One that was made in an earlier run and is known to nobody by now
        for (int i = 1; m.ready && !m.demo && i < m.n_box; i++)
            if (m.box[i] && *m.box[i]->jid == '#' && m.box[i]->jid[1] >= '0' && m.box[i]->jid[1] <= '9' && !engine_pending() && !box_held(i)) box_merge(i, 0);
        u64 h = 1;
        for (int i = 1; i < m.n_box; i++)
            if (m.box[i]) {
                Mailbox *b = m.box[i];
                box_remembered(b, true);
                if (*b->jid == '#' && b->role != ROLE_NONE) // made by the server by now?
                    for (int k = 1; k < m.n_box; k++)
                        if (m.box[k] && k != i && m.box[k]->account == b->account && m.box[k]->role == b->role) { box_merge(i, k); break; }
            }
        for (int i = 1; i < m.n_box; i++)
            if (m.box[i]) h = hash_bytes(&(int[2]){i, (int)m.box[i]->role}, 8, h);
        if (h != roles_seen) { roles_seen = h; rehot_all(); }
        m.order_dirty = true;
    }
    if (what & CH_ACCOUNTS) {
        u64 h = 1;
        for (int a = 0; a < m.accounts.n; a++) {
            h ^= key_nocase(m.accounts.v[a]->email) * (u64)(a + 1);
            for (int i = 0; i < m.accounts.v[a]->identities.n; i++) h = h * 31 + key_nocase(m.accounts.v[a]->identities.v[i].email);
        }
        if (h != faces_seen) { faces_seen = h; rehot_all(); }
    }
    touch(what);
}
void account_say(Account *a, const char *what) {
    if (!a) return;
    set_str(&a->error, what);
    a->told = a->news = true;
    touch(CH_ACCOUNTS);
}
void model_op_failed(const Op *o, const char *why) {
    Account *a = account_of(o->account);
    if (o->type == OP_WITHDRAW) draft_not_taken(o->temp); // its composer, if it is still there, says it as well
    if (o->type == OP_SEND || o->type == OP_FILED) model_sent(o->temp, SENT_NO, why);
    else account_say(a, why);
    char *ref = temp_ref(o->temp);
    if (o->type == OP_PUT && o->from) (str_eq(o->kind, "CalendarEvent") ? event_moved_back : contact_moved_back)(o->account, ref, o->from, o->from_jid);
    int box = o->type == OP_BOX_NEW ? model_box_id(o->account, ref) : 0;
    free(ref);
    // An archive that the server does not make, in what somebody shares: it goes again, and the engine sends the letters as they are
    for (int k = 0; o->type == OP_BOXES && !box && k < o->n_add; k++) if (*o->add[k] == '#') { const Mailbox *b = box_get(model_box_id(o->account, o->add[k])); if (b && b->role && *b->jid == '#') box = b->id; }
    if (box) {
        for (int i = 1; i < m.n_em; i++) {
            Email *e = m.em[i];
            if (!e || !email_in(e, box)) continue;
            for (int k = e->boxes.n; k-- > 0;) if (e->boxes.v[k] == box) vec_del(&e->boxes, k);
            if (email_live(i)) email_end(e, false);
        }
        box_drop(box);
        touch(CH_BOXES);
    }
    touch(CH_ACCOUNTS);
}

// ── Kept on disk, a moment after the last change ────────────────
static const Keeper KEEPERS[KEEP_COUNT] = {
    [KEEP_LABELS] = {"labels", labels_save, labels_load}, [KEEP_BOXES] = {"boxes", boxes_save, boxes_load},
    [KEEP_TEMPLATES] = {"templates", templates_save, templates_load}, [KEEP_RULES] = {"rules", rules_save, rules_load},
    [KEEP_RECENT] = {"recent", recent_save, recent_load},
    [KEEP_SAVED] = {"searches", saved_save, saved_load}, [KEEP_PEOPLE] = {"people", people_save, people_load},
    [KEEP_BLOCKED] = {"blocked", blocked_save, blocked_load}, [KEEP_TIMES] = {"times", times_save, times_load},
    [KEEP_OUTBOX] = {"outbox", outbox_save, outbox_load}, [KEEP_SEALS] = {"opened", seals_save, seals_load}};
static u32 keep_dirty;
static int keep_timer;
void keep_with(Keep k, Op *op) {
    JW w = {0};
    jw_obj(&w);
    KEEPERS[k].save(&w);
    jw_end_obj(&w);
    keep_dirty &= ~(1u << k);
    engine_push_with(op, KEEPERS[k].key, w.b.p);
    buf_free(&w.b);
}
void keep_now(void) {
    for (int k = 0; k < KEEP_COUNT && !m.demo; k++) {
        if (!(keep_dirty & 1u << k)) continue;
        JW w = {0};
        jw_obj(&w);
        KEEPERS[k].save(&w);
        jw_end_obj(&w);
        engine_save_blob(KEEPERS[k].key, w.b.p);
        buf_free(&w.b);
    }
    keep_dirty = 0;
}
static void keep_due(void *user) { (void)user; keep_timer = 0; keep_now(); }
void keep(Keep k) {
    if (m.demo || !m.ready) return;
    keep_dirty |= 1u << k;
    if (!keep_timer) keep_timer = loop_timer(1, keep_due, NULL);
}
// The files could not be read at the start and can be now: what they hold joins what
// has gathered since
static bool read_again;
bool mail_read(void) { return m.demo || read_again || engine_locked(); }
void model_kept_again(void) {
    if (!m.ready || m.demo) return;
    read_again = true;
    keep_load_all();
    for (int i = 1; i < m.n_box; i++) if (m.box[i]) { box_remembered(m.box[i], false); box_remembered(m.box[i], true); }
    for (int k = 0; k < KEEP_COUNT; k++) keep((Keep)k);
    lists_drop_search();
    rehot_all();
    touch(CH_ACCOUNTS | CH_BOXES | CH_EMAILS | CH_SETTINGS | CH_OUTBOX);
}
bool mail_locked(void) { return !m.demo && engine_locked(); }
bool mail_key_full(void) { return !m.demo && engine_key_full(); }
bool mail_key_lost(void) { return !m.demo && engine_key_lost(); }
void mail_start_afresh(void) { if (!m.demo) engine_start_afresh(); }
void keep_load_all(void) {
    for (int k = 0; k < KEEP_COUNT; k++) {
        char *s = engine_load_blob(KEEPERS[k].key);
        if (!s) continue;
        Arena a = {0};
        Json *j = json_parse(&a, s, strlen(s));
        if (j) KEEPERS[k].load(j);
        arena_free(&a);
        free(s);
    }
}

// ── Numbers ─────────────────────────────────────────────────────
// Names for what the server has not named yet: unique for good, as ops outlive a restart
int temp_last;
int temp_next(void) {
    temp_last = temp_last >= 0x7FFFFFF0 ? 1 : temp_last + 1;
    keep(KEEP_OUTBOX);
    return temp_last;
}
char *temp_ref(int temp) {
    char t[16];
    snprintf(t, sizeof t, "#%d", temp);
    return xstrdup(t);
}

// ── Start and end ───────────────────────────────────────────────
void mail_init(bool demo) {
    if (m.ready) mail_shutdown();
    ChangeFn fn = m.on_change; void *user = m.change_user;
    NewMailFn nfn = m.on_new; void *nuser = m.new_user;
    m = (Model){.demo = demo, .on_change = fn, .change_user = user, .on_new = nfn, .new_user = nuser, .epoch = 1, .version = 1};
    roles_seen = faces_seen = 0;
    // Numbers for new things start anywhere, in case the file with the last one cannot be read
    random_bytes(&temp_last, sizeof temp_last);
    temp_last = (temp_last & 0xFFFFFFF) + 1000;
    if (demo) demo_fill();
    else { keep_load_all(); engine_start(); }
    m.ready = true;
    if (!demo) rules_news();
    m.epoch++;
    times_check();
    touch(CH_ACCOUNTS | CH_BOXES | CH_EMAILS | CH_CALENDAR | CH_CONTACTS | CH_SETTINGS);
}
void mail_shutdown(void) {
    if (!m.ready) return;
    exports_stop();
    act_commit();
    outbox_flush();
    rules_flush();
    keep_now();
    if (keep_timer) loop_cancel(keep_timer);
    keep_timer = 0;
    if (!m.demo) engine_stop();
    m.ready = read_again = false;
    act_reset(); times_reset(); drafts_reset(); templates_reset(); rules_reset(); people_reset(); block_reset(); calendar_reset(); lists_reset(); search_reset(); searches_reset(); demo_reset();
    for (int i = 1; i < m.n_em; i++) after_frame(email_old, m.em[i]); // the setup ends the demo in the middle of a frame
    for (int i = 1; i < m.n_th; i++) {
        if (m.th[i].cap) free(m.th[i].e.v);
        if (m.th[i].pub) { after_frame(free, m.th[i].pub->emails.v); after_frame(free, m.th[i].pub); }
    }
    for (int i = 1; i < m.n_box; i++) after_frame(box_free, m.box[i]);
    for (int i = 0; i < m.accounts.n; i++) after_frame(account_free, m.accounts.v[i]);
    for (int i = 0; i < m.labels.n; i++) after_frame(klabel_free, m.labels.v[i]);
    vec_free(&m.accounts); vec_free(&m.labels); vec_free(&renumbered); vec_free(&m.box_order); vec_free(&m.journal);
    for (int i = 0; i < opened_letters.n; i++) free(opened_letters.v[i].jid);
    vec_free(&opened_letters);
    for (int i = 0; i < awaited.n; i++) { if (awaited.v[i]->timer) loop_cancel(awaited.v[i]->timer); free(awaited.v[i]); }
    vec_free(&awaited);
    dict_free(&opened_at);
    free(m.box); free(m.em); free(m.hot); free(m.th); free(kept);
    kept = NULL; n_kept = 0;
    dict_free(&m.by_jid); dict_free(&m.by_thread); dict_free(&m.by_box);
    m = (Model){.on_change = m.on_change, .change_user = m.change_user, .on_new = m.on_new, .new_user = m.new_user, .posted = m.posted};
}
