// Actions: applied here at once, told to the engine as ops, and remembered so
// that they can be taken back and done again. An action is a list of changes,
// each with the thing before and after; undoing puts the first back.
#include "mail/model.h"
#include "mail/jmap_map.h"

typedef struct { Kind kind; int id; void *before, *after; bool quiet; } Change; // quiet: see act_quiet
typedef struct {
    char *name;
    Vec(Change) changes;
    bool hold;        // its ops wait, as they cannot be taken back
    Vec(Op *) held;
    int timer;
} Action;
typedef Vec(Action *) Actions;
static Actions done, undone;
static Action *cur;
static int depth;
bool act_restoring, act_quiet;
static bool sending; // inside an action or its reversal: ops are gathered
static bool undoing;
static struct { bool on; Ints no; Dict is; MayNot why; } trial; // a deed that is only asked for: nothing is begun, made or changed
static bool counting;      // a deed is asked for by a person: its name counts what may be changed
static Ints allowed;       // these
static const Ints *may_be; // or NULL: all of them
static bool lent(const Email *e) { const Account *a = account_get(e->account); return a && a->parent; } // it lies with somebody else
static struct { Vec(Op *) ops; Vec(u64) keys; } batch;
enum { MAX_UNDO = 200 };
static const double HOLD = 12; // seconds in which even a deletion can be undone

// ── Emails as things that change ────────────────────────────────
EState state_of(const Email *e) {
    EState s = {.flags = e->flags, .snooze = e->snooze_until, .gone = !email_live(e->id)};
    for (int i = 0; i < e->boxes.n; i++) vec_push(&s.boxes, e->boxes.v[i]);
    for (int i = 0; i < e->labels.n; i++) vec_push(&s.labels, e->labels.v[i]);
    return s;
}
void state_free(EState *s) { vec_free(&s->boxes); vec_free(&s->labels); }
void state_box(EState *s, int box, bool on) {
    for (int i = 0; i < s->boxes.n; i++) if (s->boxes.v[i] == box) { if (!on) vec_del(&s->boxes, i); return; }
    if (on && box) vec_push(&s->boxes, box);
}
static EState *state_copy(const EState *s) {
    EState *c = xcalloc(1, sizeof *c);
    c->flags = s->flags; c->snooze = s->snooze; c->gone = s->gone;
    for (int i = 0; i < s->boxes.n; i++) vec_push(&c->boxes, s->boxes.v[i]);
    for (int i = 0; i < s->labels.n; i++) vec_push(&c->labels, s->labels.v[i]);
    return c;
}
static bool state_eq(const EState *a, const EState *b) {
    return a->flags == b->flags && a->snooze == b->snooze && a->gone == b->gone && ints_eq(a->boxes.v, a->boxes.n, b->boxes.v, b->boxes.n) &&
           ints_eq(a->labels.v, a->labels.n, b->labels.v, b->labels.n);
}
static bool set_eq(const int *a, int na, const int *b, int nb) {
    if (na != nb) return false;
    for (int i = 0; i < na; i++) if (!ints_has(b, nb, a[i])) return false;
    return true;
}

// One op for all emails that change in the same way
static void batch_op(Op *o, int account, const char *jid) {
    u64 key = (u64)o->type * 1000003u + (u64)o->account;
    for (int i = 0; i < o->n_add; i++) key = key * 31 + hash_str(o->add[i]);
    for (int i = 0; i < o->n_remove; i++) key = key * 37 + hash_str(o->remove[i]) + 1;
    for (int i = 0; i < batch.ops.n; i++)
        if (batch.keys.v[i] == key && batch.ops.v[i]->type == o->type && batch.ops.v[i]->account == o->account) { op_id(batch.ops.v[i], &batch.ops.v[i]->jids, &batch.ops.v[i]->n, account, jid); op_free(o); return; }
    op_id(o, &o->jids, &o->n, account, jid);
    vec_push(&batch.ops, o);
    vec_push(&batch.keys, key);
}
// Something moves to another account: what this same action has just told the old one about it is not needed there, and
// if the move fails it has to be as it was
void batch_forget(int account, const char *jid) {
    for (int i = batch.ops.n; sending && i-- > 0;) {
        Op *o = batch.ops.v[i];
        if (o->account != account || o->type != OP_PUT || o->n != 1 || !str_eq(o->jids[0], jid)) continue;
        op_free(o);
        vec_del(&batch.ops, i);
        vec_del(&batch.keys, i);
    }
}
// A changed day (o) is put back into a series that this same action has just changed. What the server has of that day and we
// do not show, its files above all, must not go with the deleting before it. True: o went into the op that makes the series
bool batch_day(Op *o) {
    char *rid = str_ifind(o->json, "recurrenceOverrides/") ? xstrdup(str_ifind(o->json, "recurrenceOverrides/")) : NULL, *gone = NULL;
    if (!rid) return false;
    rid[strcspn(rid, "\"")] = 0;
    Buf b = {0};
    buf_fmt(&b, "{\"%s\":null}", rid);
    gone = b.p;
    free(rid);
    bool in = false;
    for (int i = batch.ops.n; sending && i-- > 0 && !in;) {
        Op *x = batch.ops.v[i];
        if (x->account != o->account || x->type != OP_PUT || !str_eq(x->kind, o->kind)) continue;
        if (x->n == 1 && str_eq(x->jids[0], o->jids[0]) && str_eq(x->json, gone)) { op_free(x); vec_del(&batch.ops, i); vec_del(&batch.keys, i); continue; }
        if (x->n || *o->jids[0] != '#' || atoi(o->jids[0] + 1) != x->temp) continue;
        char *fine = exception_within_json(o->json, x->json), *json = object_patched_json(x->json, fine ? fine : o->json);
        free(x->json); free(fine);
        x->json = json;
        in = true;
    }
    free(gone);
    if (in) { op_free(o); return true; }
    char *on = engine_object(o->account, o->kind, o->jids[0]), *fine = on ? exception_within_json(o->json, on) : NULL;
    if (fine) { free(o->json); o->json = fine; }
    free(on);
    return false;
}
void send_op(Op *o) {
    if (sending) { vec_push(&batch.ops, o); vec_push(&batch.keys, 0); return; }
    if (m.demo) demo_push(o); else engine_push(o);
}
static void batch_group(void) { // where a gesture changes both the mailbox and a keyword, the server takes both or neither
    static u32 last;
    bool words = false, places = false;
    for (int i = 0; i < batch.ops.n; i++) words |= batch.ops.v[i]->type == OP_KEYWORDS, places |= batch.ops.v[i]->type == OP_BOXES;
    if (!words || !places) return;
    last = last ? last + 1 : (u32)clock_now(); // not one of the run before: ops wait over a restart
    typeof(batch) sorted = {0}; // the mailboxes first: by them it is decided
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < batch.ops.n; i++) {
            Op *o = batch.ops.v[i];
            if ((o->type == OP_KEYWORDS) != pass) continue;
            if (o->type == OP_KEYWORDS || o->type == OP_BOXES) o->group = last;
            vec_push(&sorted.ops, o); vec_push(&sorted.keys, batch.keys.v[i]);
        }
    vec_free(&batch.ops); vec_free(&batch.keys);
    batch = sorted;
}
// One gesture at a series, its rule and its changed days, is one change for the server: it writes to the guests about each, and
// Stalwart 0.15 forgets the whole list of days with the last of them, so that what comes next cannot reach into it
static void batch_series(void) {
    for (int i = 0; i < batch.ops.n; i++) {
        Op *a = batch.ops.v[i];
        for (int k = i + 1; a->type == OP_PUT && a->n == 1 && !a->temp && str_eq(a->kind, "CalendarEvent") && k < batch.ops.n; k++) {
            Op *b = batch.ops.v[k];
            if (b->n != 1 || b->account != a->account || !str_eq(b->jids[0], a->jids[0])) continue;
            char *both = b->type == OP_PUT && !b->temp && str_eq(b->kind, a->kind) ? patches_joined_json(a->json, b->json) : NULL;
            if (!both) break;
            free(a->json);
            a->json = both;
            a->quiet &= b->quiet;
            op_free(b);
            vec_del(&batch.ops, k); vec_del(&batch.keys, k);
            k--;
        }
    }
}
static void batch_out(Action *hold) {
    sending = false;
    batch_group();
    batch_series();
    for (int i = 0; i < batch.ops.n; i++) { if (hold) vec_push(&hold->held, batch.ops.v[i]); else send_op(batch.ops.v[i]); }
    batch.ops.n = batch.keys.n = 0;
}
static int aimed; // the mailbox into which the person is moving letters just now
static void email_ops(const Email *e, const EState *a, const EState *b) {
    if (str_starts(e->jid, "out:")) return; // only shown here
    if (b->gone) {
        if (a->gone) return;
        Op *d = op_new(OP_DESTROY, e->account); // it says where the letter was seen: what lies anywhere else by then is not meant
        for (int i = 0; i < a->boxes.n; i++) {
            Mailbox *t = box_get(a->boxes.v[i]);
            if (t) op_id(d, &d->remove, &d->n_remove, t->account, t->jid);
        }
        batch_op(d, e->account, e->jid);
        return;
    }
    u32 on = b->flags & ~a->flags, off = a->flags & ~b->flags;
    Op *k = op_new(OP_KEYWORDS, e->account), *x = op_new(OP_BOXES, e->account);
    for (u32 f = 1; f && f <= F_IMPORTANT; f <<= 1) {
        const char *kw = (on | off) & f ? kw_of_flag(f) : NULL;
        if (!kw) continue;
        if (on & f) op_word(k, &k->add, &k->n_add, kw); else op_word(k, &k->remove, &k->n_remove, kw);
        if (f != F_JUNK) continue;
        if (on & f) op_word(k, &k->remove, &k->n_remove, "$notjunk"); else if (!undoing) op_word(k, &k->add, &k->n_add, "$notjunk"); // taking back "spam" teaches the filter nothing
    }
    for (int i = 0; i < b->labels.n; i++) {
        Label *l = label_get(b->labels.v[i]);
        if (l && !ints_has(a->labels.v, a->labels.n, l->id)) op_word(k, &k->add, &k->n_add, l->keyword);
    }
    for (int i = 0; i < a->labels.n; i++) {
        Label *l = label_get(a->labels.v[i]);
        if (l && !ints_has(b->labels.v, b->labels.n, l->id)) op_word(k, &k->remove, &k->n_remove, l->keyword);
    }
    if (a->snooze != b->snooze) {
        char kw[40];
        if (b->snooze) { kw_snooze(kw, b->snooze); op_word(k, &k->add, &k->n_add, kw); }
        if (a->snooze) { kw_snooze(kw, a->snooze); op_word(k, &k->remove, &k->n_remove, kw); }
    }
    for (int i = 0; i < b->boxes.n; i++) {
        Mailbox *t = box_get(b->boxes.v[i]);
        if (t && (t->id == aimed || !ints_has(a->boxes.v, a->boxes.n, t->id))) op_id(x, &x->add, &x->n_add, t->account, t->jid); // also when it lies there already: somebody may be taking it out just now
    }
    for (int i = 0; i < a->boxes.n; i++) {
        Mailbox *t = box_get(a->boxes.v[i]);
        if (t && !ints_has(b->boxes.v, b->boxes.n, t->id)) op_id(x, &x->remove, &x->n_remove, t->account, t->jid);
    }
    if (x->n_add || x->n_remove) batch_op(x, e->account, e->jid); else op_free(x);
    if (k->n_add || k->n_remove) batch_op(k, e->account, e->jid); else op_free(k);
}
static void email_become(Email *e, const EState *to) {
    EState now = state_of(e);
    if (state_eq(&now, to)) { state_free(&now); return; }
    email_ops(e, &now, to);
    if (to->gone != now.gone && to->gone) email_hide(e, true);
    bool counted = email_live(e->id);
    if (counted) email_begin(e, true);
    e->boxes.n = e->labels.n = 0;
    for (int i = 0; i < to->boxes.n; i++) if (box_get(to->boxes.v[i])) vec_push(&e->boxes, to->boxes.v[i]);
    for (int i = 0; i < to->labels.n; i++) vec_push(&e->labels, to->labels.v[i]);
    e->flags = to->flags;
    bool timed = e->snooze_until != to->snooze;
    e->snooze_until = to->snooze;
    if (counted) email_end(e, true);
    if (!to->gone && now.gone) email_hide(e, false);
    if (timed && to->snooze && !lent(e)) times_note(to->snooze);
    state_free(&now);
}
static void merge_ids(Ints *cur_ids, const Ints *from, const Ints *to) {
    for (int i = cur_ids->n; i-- > 0;) if (ints_has(from->v, from->n, cur_ids->v[i]) && !ints_has(to->v, to->n, cur_ids->v[i])) vec_del(cur_ids, i);
    for (int i = 0; i < to->n; i++) if (!ints_has(from->v, from->n, to->v[i]) && !ints_has(cur_ids->v, cur_ids->n, to->v[i])) vec_push(cur_ids, to->v[i]);
}
static void kemail_put(int id, const void *from, const void *to) {
    if (id >= m.n_em || !m.em[id] || !to) return;
    Email *e = m.em[id];
    const EState *a = from, *b = to;
    EState now = state_of(e);
    if (state_eq(&now, a)) { email_become(e, b); state_free(&now); return; }
    // Something else has changed it since: carry over only the difference
    now.flags = (now.flags & ~(a->flags & ~b->flags)) | (b->flags & ~a->flags);
    merge_ids(&now.boxes, &a->boxes, &b->boxes);
    merge_ids(&now.labels, &a->labels, &b->labels);
    if (set_eq(now.boxes.v, now.boxes.n, b->boxes.v, b->boxes.n)) { now.boxes.n = 0; for (int i = 0; i < b->boxes.n; i++) vec_push(&now.boxes, b->boxes.v[i]); }
    if (now.snooze == a->snooze) now.snooze = b->snooze;
    if (now.gone == a->gone) now.gone = b->gone;
    if (now.gone || now.boxes.n || !b->boxes.n) email_become(e, &now);
    state_free(&now);
}
void email_put(Email *e, const EState *to) {
    if (!sending) { change_email(e, to); return; }
    EState now = state_of(e);
    kemail_put(e->id, &now, to);
    state_free(&now);
}
void boxes_send(int account, const char *jid, int to, int from) {
    const Mailbox *in = box_get(to), *out = box_get(from);
    if (!in || !out) return;
    Op *o = op_new(OP_BOXES, account);
    op_id(o, &o->add, &o->n_add, in->account, in->jid);
    op_id(o, &o->remove, &o->n_remove, out->account, out->jid);
    if (sending) { batch_op(o, account, jid); return; }
    op_id(o, &o->jids, &o->n, account, jid);
    send_op(o);
}
static void *kemail_copy(const void *p) { return state_copy(p); }
static void kemail_free(void *p) { state_free(p); free(p); }
static const KindInfo kind_email = {NULL, kemail_copy, kemail_free, kemail_put};
static const KindInfo *const KINDS[K_KINDS] = {[K_EMAIL] = &kind_email, [K_BOX] = &kind_box, [K_LABEL] = &kind_label, [K_TEMPLATE] = &kind_template,
    [K_RULE] = &kind_rule, [K_CONTACT] = &kind_contact, [K_EVENT] = &kind_event, [K_CALENDAR] = &kind_calendar, [K_BLOCK] = &kind_block, [K_SAVED] = &kind_saved, [K_IMPORT] = &kind_import};

// ── What somebody else's mailbox allows ─────────────────────────
static May bad(MayNot *why, May may, const Mailbox *b, Role role, int account) {
    if (why) *why = (MayNot){1, may, b ? b->id : 0, account, role};
    return may;
}
static May refused(const Email *e, const EState *now, const EState *to, MayNot *why) {
    const Account *acc = account_get(e->account);
    const u32 flags = now->flags ^ to->flags;
    if (acc && acc->readonly && !state_eq(now, to)) return bad(why, MAY_NOT_MARK, now->boxes.n ? box_get(now->boxes.v[0]) : NULL, ROLE_NONE, e->account);
    for (int i = 0; i < now->boxes.n && lent(e); i++) { // in one's own accounts only reading is asked
        const Mailbox *b = box_get(now->boxes.v[i]);
        if (b && !b->may_remove && (to->gone || !ints_has(to->boxes.v, to->boxes.n, b->id))) return bad(why, MAY_NOT_LEAVE, b, ROLE_NONE, e->account);
    }
    if (to->gone || !acc) return MAY;
    for (int i = 0; i < to->boxes.n; i++) {
        const Mailbox *b = box_get(to->boxes.v[i]);
        if (b && !b->may_add && lent(e) && !ints_has(now->boxes.v, now->boxes.n, b->id)) return bad(why, MAY_NOT_ENTER, b, ROLE_NONE, e->account);
    }
    const bool words = lent(e) && ((flags & ~(u32)F_SEEN) || now->snooze != to->snooze || !set_eq(now->labels.v, now->labels.n, to->labels.v, to->labels.n));
    for (int i = 0; i < now->boxes.n; i++) { // as RFC 8621 has it: each mailbox that it lies in has to allow it
        const Mailbox *b = box_get(now->boxes.v[i]);
        if (b && ((flags & F_SEEN && !b->may_seen) || (words && !b->may_keywords))) return bad(why, MAY_NOT_MARK, b, ROLE_NONE, e->account);
    }
    return MAY;
}

// ── Recording ───────────────────────────────────────────────────
static void name_retire(char *name);
static void action_free(Action *a, bool purge) {
    if (a->timer) loop_cancel(a->timer);
    for (int i = 0; i < a->held.n; i++) op_free(a->held.v[i]);
    for (int i = 0; i < a->changes.n; i++) {
        Change *c = &a->changes.v[i];
        if (purge && c->kind == K_EMAIL && c->after && ((EState *)c->after)->gone) email_purge(c->id);
        if (c->before) KINDS[c->kind]->free(c->before);
        if (c->after) KINDS[c->kind]->free(c->after);
    }
    vec_free(&a->held); vec_free(&a->changes);
    name_retire(a->name);
    free(a);
}
// Views know an action by the address of its name (act_last): the names of the last ones stay, so that no new one gets an old address
static void name_retire(char *name) {
    static char *past[1024];
    static int next;
    if (!name) return;
    after_frame(free, past[next]);
    past[next] = name;
    next = (next + 1) % COUNT(past);
}
static void drop_all(Actions *l) {
    for (int i = 0; i < l->n; i++) action_free(l->v[i], false);
    l->n = 0;
}
// The time for second thoughts is over
static void commit(void *user) {
    Action *a = user;
    a->timer = 0;
    for (int i = 0; i < a->held.n; i++) send_op(a->held.v[i]);
    a->held.n = 0;
    for (int i = 0; i < done.n; i++) if (done.v[i] == a) { vec_del(&done, i); break; }
    action_free(a, true);
}
int act_held(int account) { // what waits here for its Undo, and for nothing else
    int n = 0;
    for (int i = 0; i < done.n; i++) for (int k = 0; done.v[i]->hold && k < done.v[i]->held.n; k++) n += done.v[i]->held.v[k]->account == account;
    return n;
}
void act_commit(void) {
    for (int i = 0; i < done.n;) {
        if (done.v[i]->hold) { loop_cancel(done.v[i]->timer); commit(done.v[i]); }
        else i++;
    }
}
void act_reset(void) {
    vec_free(&trial.no); dict_free(&trial.is); vec_free(&allowed);
    may_be = NULL;
    drop_all(&done); drop_all(&undone);
    vec_free(&done); vec_free(&undone); vec_free(&batch.ops); vec_free(&batch.keys);
    if (cur) action_free(cur, false);
    cur = NULL;
    depth = 0;
    sending = false;
}
void act_begin(void) {
    if (trial.on) return;
    if (depth++) return;
    cur = xcalloc(1, sizeof *cur);
    sending = true;
}
void act_hold(void) { if (cur && !trial.on) cur->hold = true; }
void act_end(const char *fmt, ...) {
    if (trial.on || !depth || --depth) return;
    Action *a = cur;
    cur = NULL;
    // What came to nothing is not worth a line
    bool any = false;
    for (int i = 0; i < a->changes.n; i++) {
        Change *c = &a->changes.v[i];
        any |= c->kind != K_EMAIL || !state_eq(c->before, c->after);
    }
    if (!fmt || !any) { batch_out(NULL); action_free(a, true); return; }
    va_list ap;
    va_start(ap, fmt);
    Buf b = {0};
    char t[1024]; // Georgian takes three bytes to a letter
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    // Not in the middle of a character
    int n = (int)strlen(t);
    if (n == sizeof t - 1) t[utf8_prev(t, n)] = 0;
    buf_str(&b, t);
    a->name = b.p;
    batch_out(a->hold ? a : NULL);
    drop_all(&undone);
    vec_push(&done, a);
    if (a->hold) a->timer = loop_timer(HOLD, commit, a);
    for (int i = 0; done.n > MAX_UNDO && i < done.n; i++) if (!done.v[i]->hold) { action_free(done.v[i], false); vec_del(&done, i); break; }
}
void change(Kind k, int id, const void *to) {
    const KindInfo *K = KINDS[k];
    void *live = K->get(id);
    Change c = {k, id, live ? K->copy(live) : NULL, to ? K->copy(to) : NULL, act_quiet};
    bool alone = !cur;
    K->put(id, c.before, c.after);
    if (alone) { // set up without an action (labels found on the server)
        if (c.before) K->free(c.before);
        if (c.after) K->free(c.after);
        return;
    }
    if (c.after) { // as it turned out, with the ids it was given
        void *now = K->get(id);
        K->free(c.after);
        c.after = now ? K->copy(now) : NULL;
    }
    vec_push(&cur->changes, c);
}
static MayNot left_alone;
static Role missing; // the deed wants a mailbox that the owner does not share
// The mailbox of this kind for a letter. In somebody else's account none is made: he would be the only one to see it
static int place_for(const Email *e, Role r) {
    missing = ROLE_NONE;
    const Mailbox *b = box_role(e->account, r);
    if (!lent(e)) return b ? b->id : trial.on ? -1 : box_for_role(e->account, r);
    if (b && *b->jid != '#') return b->id;
    missing = r;
    return 0;
}
void change_email(Email *e, const EState *to) {
    MayNot why;
    EState was = state_of(e);
    May no = refused(e, &was, to, &why);
    if (!no && missing) no = bad(&why, MAY_NOWHERE, NULL, missing, e->account);
    missing = ROLE_NONE;
    state_free(&was);
    if (trial.on) {
        if (no && !trial.no.n) trial.why = why;
        if (no && !dict_get(&trial.is, dict_of(e->id))) vec_push(&trial.no, e->id), dict_set(&trial.is, dict_of(e->id), 1);
        return;
    }
    if (no) return; // act_allowed has said so before, or it is the model's own doing
    if (!cur) { // the model's own doing: sent, but not undoable
        sending = true;
        email_become(e, to);
        batch_out(NULL);
        return;
    }
    Change c = {K_EMAIL, e->id, NULL, NULL, false};
    EState now = state_of(e);
    c.before = state_copy(&now);
    state_free(&now);
    email_become(e, to);
    now = state_of(e);
    c.after = state_copy(&now);
    state_free(&now);
    vec_push(&cur->changes, c);
}
bool act_gone(int id) {
    for (int i = 0; i < done.n; i++)
        for (int k = 0; done.v[i]->hold && k < done.v[i]->changes.n; k++) {
            const Change *c = &done.v[i]->changes.v[k];
            if (c->kind == K_EMAIL && c->id == id && c->after && ((const EState *)c->after)->gone) return true;
        }
    return false;
}
bool box_held(int id) { // is it made by an op that waits for second thoughts
    Mailbox *b = box_get(id);
    for (int i = 0; b && i < done.n; i++)
        for (int k = 0; k < done.v[i]->held.n; k++) {
            char ref[16];
            snprintf(ref, sizeof ref, "#%d", done.v[i]->held.v[k]->temp);
            if (done.v[i]->held.v[k]->type == OP_BOX_NEW && str_eq(ref, b->jid)) return true;
        }
    return false;
}
void act_rename_box(int from, int to) {
    Actions *l[] = {&done, &undone};
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < l[k]->n; i++)
            for (int c = 0; c < l[k]->v[i]->changes.n; c++) {
                Change *x = &l[k]->v[i]->changes.v[c];
                EState *s[] = {x->before, x->after};
                for (int j = 0; x->kind == K_EMAIL && j < 2; j++)
                    for (int b = 0; b < s[j]->boxes.n; b++) if (to && s[j]->boxes.v[b] == from) s[j]->boxes.v[b] = to;
            }
}
void act_group_begin(void) { act_begin(); }
void act_group_end(const char *what) { act_end(what ? "%s" : NULL, what); }
// What was done without a word is taken back and done again without one. Only what was made and is to go again depends on whether somebody has been told of it since: the kind knows
static bool quiet_flip(const Change *c, bool back) { return c->quiet && (!back || c->before); }
static bool flip(Actions *from, Actions *to, bool back, char *what, int max) {
    if (!from->n || cur) return false;
    Action *a = from->v[--from->n];
    sending = true;
    act_restoring = a->hold && back;
    undoing = back;
    for (int i = 0; i < a->changes.n; i++) {
        Change *c = &a->changes.v[back ? a->changes.n - 1 - i : i];
        act_quiet = quiet_flip(c, back);
        KINDS[c->kind]->put(c->id, back ? c->after : c->before, back ? c->before : c->after);
    }
    act_quiet = false;
    act_restoring = undoing = false;
    if (a->hold && back) {
        // Nothing was sent, so there is nothing to send back
        for (int i = 0; i < batch.ops.n; i++) op_free(batch.ops.v[i]);
        batch.ops.n = batch.keys.n = 0;
        for (int i = 0; i < a->held.n; i++) op_free(a->held.v[i]);
        a->held.n = 0;
        if (a->timer) loop_cancel(a->timer);
        a->timer = 0;
    }
    batch_out(a->hold && !back ? a : NULL);
    if (a->hold && !back) a->timer = loop_timer(HOLD, commit, a);
    if (what && max > 0) {
        snprintf(what, (size_t)max, "%s", a->name);
        size_t n = strlen(what);
        while (n && ((u8)a->name[n] & 0xC0) == 0x80) what[--n] = 0; // no half characters
    }
    for (int i = 0; back && i < a->changes.n; i++) if (a->changes.v[i].kind == K_IMPORT && import_cut(a->changes.v[i].id)) { action_free(a, false); return true; }
    vec_push(to, a);
    return true;
}
bool act_undo(char *what, int max) { return flip(&done, &undone, true, what, max); }
bool act_redo(char *what, int max) { return flip(&undone, &done, false, what, max); }
Hears act_hears(bool back, const char **name) {
    const Actions *from = back ? &done : &undone;
    const Action *a = from->n ? from->v[from->n - 1] : NULL;
    if (name) *name = a ? a->name : NULL;
    Hears who = HEARS_NOBODY;
    for (int i = 0; a && i < a->changes.n && !who; i++) if (a->changes.v[i].kind == K_EVENT && !quiet_flip(&a->changes.v[i], back)) who = event_hears(a->changes.v[i].id, back ? a->changes.v[i].before : a->changes.v[i].after);
    return who;
}
const char *act_last(void) { return done.n ? done.v[done.n - 1]->name : NULL; }
bool act_stuck(MayNot *why) {
    const Action *a = done.n ? done.v[done.n - 1] : NULL;
    MayNot no;
    for (int i = 0; a && !a->hold && i < a->changes.n; i++) { // as the rights are now
        const Change *c = &a->changes.v[i];
        if (c->kind == K_IMPORT && import_stuck(c->id, why)) return true;
        const Email *e = c->kind == K_EMAIL && c->before && c->after && c->id < m.n_em ? m.em[c->id] : NULL;
        if (e && refused(e, c->after, c->before, why ? why : &no)) return true;
    }
    return false;
}
void act_forget(void) {
    if (done.n && !done.v[done.n - 1]->hold) action_free(done.v[--done.n], false);
}
int act_changed(int *emails, int n) {
    const Action *a = done.n ? done.v[done.n - 1] : NULL;
    u8 *has = xcalloc((size_t)m.n_em + 1, 1);
    int k = 0;
    for (int i = 0; a && i < a->changes.n; i++) if (a->changes.v[i].kind == K_EMAIL && a->changes.v[i].id < m.n_em) has[a->changes.v[i].id] = 1;
    for (int i = 0; i < n; i++) if (emails[i] > 0 && emails[i] < m.n_em && has[emails[i]]) emails[k++] = emails[i];
    free(has);
    return k;
}
MayNot act_left_alone(void) {
    const MayNot was = left_alone;
    left_alone = (MayNot){0};
    return was;
}

// ── Names ───────────────────────────────────────────────────────
const char *count_text(const int *emails, int n) {
    static char out[96];
    int threads = 0, letters = 0;
    u64 *seen = xcalloc((size_t)m.n_th / 64 + 1, sizeof *seen);
    for (int i = 0; i < n; i++) {
        if (!email_live(emails[i])) continue;
        int t = m.hot[emails[i]].thread;
        letters++;
        threads += !(seen[t >> 6] >> (t & 63) & 1);
        seen[t >> 6] |= 1ull << (t & 63);
    }
    free(seen);
    bool whole = list_threads();
    if (whole && threads == 1) { // one letter out of a conversation is not the conversation
        for (int i = 0; i < n; i++) {
            if (!email_live(emails[i])) continue;
            const TNode *t = &m.th[m.hot[emails[i]].thread];
            int shown = 0;
            for (int k = 0; k < t->n; k++) shown += !(m.hot[thread_ids(t)[k]].roles & (HIDDEN_ROLES | ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_DRAFTS)));
            whole = letters >= shown;
            break;
        }
    }
    int k = whole ? threads : letters;
    if (k == 1) snprintf(out, sizeof out, "%s", whole ? tr("1 conversation") : tr("1 letter"));
    else snprintf(out, sizeof out, whole ? tr("%d conversations") : tr("%d letters"), k);
    return out;
}
const char *box_said(const Mailbox *b) {
    static const char *const ROLES[] = {[ROLE_INBOX] = "Inbox", [ROLE_ARCHIVE] = "Archive", [ROLE_DRAFTS] = "Drafts", [ROLE_SENT] = "Sent", [ROLE_TRASH] = "Trash",
                                        [ROLE_JUNK] = "Spam", [ROLE_SNOOZED] = "Snoozed", [ROLE_SCHEDULED] = "Scheduled", [ROLE_TEMPLATES] = "Templates"};
    return b->role > ROLE_NONE && b->role < COUNT(ROLES) ? tr(ROLES[b->role]) : b->name;
}

static const char *those_text(const int *emails, int n) {
    if (!counting || !may_be) return count_text(emails, n);
    Ints v = {0};
    Dict may = {0};
    for (int i = 0; i < may_be->n; i++) dict_set(&may, dict_of(may_be->v[i]), 1);
    for (int i = 0; i < n; i++) if (dict_get(&may, dict_of(emails[i]))) vec_push(&v, emails[i]);
    const char *out = count_text(v.v, v.n);
    vec_free(&v);
    dict_free(&may);
    return out;
}

// ── The actions ─────────────────────────────────────────────────
static bool set_flag(const int *emails, int n, u32 flag, bool on) {
    bool any = false;
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || !(e->flags & flag) == !on) continue;
        EState s = state_of(e);
        if (on) s.flags |= flag; else s.flags &= ~flag;
        change_email(e, &s);
        state_free(&s);
        any = true;
    }
    return any;
}
void act_seen(const int *emails, int n) {
    if (cur) return;
    // Several at once still make one op
    sending = true;
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || e->flags & F_SEEN) continue;
        EState was = state_of(e), s = state_of(e);
        s.flags |= F_SEEN;
        if (!refused(e, &was, &s, NULL)) email_become(e, &s); // nobody asked for it, so nobody is told either
        state_free(&was), state_free(&s);
    }
    for (int i = 0; i < batch.ops.n; i++) batch.ops.v[i]->quiet = true;
    batch_out(NULL);
}
static bool any_lent(const int *emails, int n) {
    bool some = false;
    for (int i = 0; i < m.accounts.n; i++) some |= m.accounts.v[i]->parent != 0;
    for (int i = 0; some && i < n; i++) if (email_live(emails[i]) && lent(m.em[emails[i]])) return true;
    return false;
}
static void do_flag(const int *emails, int n, u32 flag, bool on) {
    const char *c = those_text(emails, n);
    act_begin();
    // A star or pin on a conversation sits on its newest letter; taking it off clears them all
    if (on && flag & (F_STAR | F_PINNED) && n > 1) {
        Dict newest = {0}; // of each conversation: there may be 100,000
        for (int i = 0; i < n; i++) {
            if (!email_live(emails[i])) continue;
            const u64 thread = dict_of(m.hot[emails[i]].thread);
            const Email *a = m.em[emails[i]], *b = email_get(dict_get(&newest, thread));
            if (!b || a->date > b->date || (a->date == b->date && a->id > b->id)) dict_set(&newest, thread, a->id);
        }
        for (int i = 0; i < n; i++) if (email_live(emails[i]) && dict_get(&newest, dict_of(m.hot[emails[i]].thread)) == emails[i]) set_flag(&emails[i], 1, flag, true);
        dict_free(&newest);
    } else set_flag(emails, n, flag, on);
    switch (flag) {
    case F_SEEN:
        // Of what somebody shares the server may still refuse some: they lie in a mailbox of the owner's that nobody here can see (465)
        if (n > 1 && any_lent(emails, n)) act_end("%s", on ? tr("Marked as read") : tr("Marked as unread"));
        else act_end(on ? tr("Marked %s as read") : tr("Marked %s as unread"), c);
        break;
    case F_STAR: act_end(on ? tr("Starred %s") : tr("Removed the star from %s"), c); break;
    case F_PINNED: act_end(on ? tr("Pinned %s") : tr("Unpinned %s"), c); break;
    case F_IMPORTANT: act_end(on ? tr("Marked %s as important") : tr("Marked %s as not important"), c); break;
    default: act_end(tr("Changed %s"), c); break;
    }
}
static bool in_flight(const Email *e) { return str_starts(e->jid, "out:"); } // waits in the outbox; mail_unsend is for those
int email_elsewhere(const Email *e, int from) {
    for (int i = 0; i < e->boxes.n; i++) {
        const Mailbox *b = box_get(e->boxes.v[i]);
        if (b && b->id != from && ROLE_BIT(b->role) & KEPT_ROLES) return b->id;
    }
    return 0;
}
static int here_of(const Email *e, int from) { // the mailbox among its own that is looked at, or 0
    const Mailbox *in = from == SMART_ALL_INBOXES ? box_role(e->account, ROLE_INBOX) : NULL;
    int box = in ? in->id : from;
    return box > 0 && email_in(e, box) ? box : 0;
}
static bool only_leaves(const Email *e, int from) { // it lies somewhere else too, so taking it out of here loses nothing
    int here = here_of(e, from);
    return here && email_elsewhere(e, here);
}
static void leave(Email *e, int from, int to) { // to: 0, or where it goes instead
    int here = here_of(e, from);
    Role r = box_get(here)->role;
    EState s = state_of(e);
    state_box(&s, here, false);
    if (to) state_box(&s, to, true);
    if (r == ROLE_JUNK) s.flags &= ~(u32)F_JUNK;
    if (r == ROLE_SNOOZED) s.snooze = 0;
    aimed = to;
    change_email(e, &s);
    aimed = 0;
    state_free(&s);
}
static void put_into(Email *e, int box) {
    EState s = state_of(e);
    s.boxes.n = 0;
    state_box(&s, box, true);
    const Mailbox *b = box_get(box); // NULL: there is none, and change_email leaves the letter alone
    if (!b || b->role != ROLE_JUNK) s.flags &= ~(u32)F_JUNK;
    if (!b || b->role != ROLE_SNOOZED) s.snooze = 0;
    aimed = box;
    change_email(e, &s);
    aimed = 0;
    state_free(&s);
}
static void do_junk(const int *emails, int n, bool junk);
static void do_archive(const int *emails, int n, int from);
static void do_delete(const int *emails, int n, int from);
static void do_move(const int *emails, int n, int box, int from) {
    Mailbox *b = box_get(box);
    if (!b) return;
    if (b->role == ROLE_JUNK) { do_junk(emails, n, true); return; }
    if (b->role == ROLE_ARCHIVE) { do_archive(emails, n, from); return; }
    if (b->role == ROLE_TRASH && from) { do_delete(emails, n, from); return; }
    char c[96];
    // Sent letters and drafts of a conversation stay where they are, unless they are all there is
    bool others = false;
    Ints go = {0};
    for (int i = 0; i < n; i++) { Email *e = email_get(emails[i]); others |= e && !(m.hot[e->id].roles & (ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_DRAFTS))); }
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || in_flight(e) || e->account != b->account || (e->boxes.n == 1 && e->boxes.v[0] == box)) continue;
        if (others && b->role != ROLE_TRASH && m.hot[e->id].roles & (ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_DRAFTS))) continue;
        vec_push(&go, e->id);
    }
    snprintf(c, sizeof c, "%s", those_text(go.v, go.n));
    act_begin();
    for (int i = 0; i < go.n; i++) {
        Email *e = m.em[go.v[i]];
        if (here_of(e, from) != box && only_leaves(e, from)) leave(e, from, box); else put_into(e, box); // a copy in a third one stays
    }
    act_end(tr("Moved %s to %s"), c, box_said(b));
    vec_free(&go);
}
static void do_copy(const int *emails, int n, int box) {
    Mailbox *b = box_get(box);
    if (!b) return;
    const char *c = those_text(emails, n);
    act_begin();
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || in_flight(e) || e->account != b->account || email_in(e, box)) continue;
        EState s = state_of(e);
        state_box(&s, box, true);
        change_email(e, &s);
        state_free(&s);
    }
    act_end(tr("Copied %s to %s"), c, box_said(b));
}
static void do_archive(const int *emails, int n, int from) {
    const char *c = those_text(emails, n);
    // Of each conversation what lies in the inbox, snoozed or in spam goes. If nothing does, what is in a mailbox of one's own; then all
    // the rest. What another conversation has in the inbox does not matter: else it would stay without a word (380)
    const u32 LYING = ROLE_BIT(ROLE_INBOX) | ROLE_BIT(ROLE_SNOOZED) | ROLE_BIT(ROLE_JUNK), REST = ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_TRASH);
    act_begin();
    u8 *first = xcalloc((size_t)m.n_th + 1, 1); // by thread: 3 less the pass that has something of it, 0: none
    for (int pass = 0; pass < 3; pass++)
        for (int i = 0; i < n; i++) {
            Email *e = email_get(emails[i]);
            if (!e || in_flight(e) || e->flags & F_DRAFT) continue;
            u32 r = m.hot[e->id].roles;
            u8 *of = &first[e->thread > 0 && e->thread < m.n_th ? e->thread : m.n_th];
            if ((pass == 0 && !(r & LYING)) || (pass == 1 && r & (REST | ROLE_BIT(ROLE_ARCHIVE))) || (pass == 2 && r & ROLE_BIT(ROLE_ARCHIVE)) || *of > 3 - pass) continue;
            *of = (u8)(3 - pass);
            if (pass && only_leaves(e, from)) { leave(e, from, place_for(e, ROLE_ARCHIVE)); continue; }
            EState s = state_of(e);
            for (int k = s.boxes.n; k-- > 0;) if (pass || ROLE_BIT(box_get(s.boxes.v[k])->role) & LYING) vec_del(&s.boxes, k);
            if (!s.boxes.n) state_box(&s, place_for(e, ROLE_ARCHIVE), true);
            s.flags &= ~(u32)F_JUNK;
            s.snooze = 0;
            change_email(e, &s);
            state_free(&s);
        }
    free(first);
    act_end(tr("Archived %s"), c);
}
static bool only_in_trash(const Email *e) { return email_in_role(e, ROLE_TRASH) && !email_elsewhere(e, 0); }
static void do_delete(const int *emails, int n, int from) {
    char c[96], where[200] = "";
    snprintf(c, sizeof c, "%s", those_text(emails, n));
    bool all = true; // only taken out of here
    act_begin();
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || in_flight(e)) continue;
        if (only_leaves(e, from)) { snprintf(where, sizeof where, "%s", box_said(box_get(here_of(e, from)))); leave(e, from, 0); continue; }
        all = false;
        if (!only_in_trash(e)) put_into(e, place_for(e, ROLE_TRASH));
    }
    if (all && *where) act_end(tr("Removed %s from %s"), c, where); else act_end(tr("Deleted %s"), c);
}
static bool one_of_many(const Email *e, int from) { return here_of(e, from) && e->boxes.n > 1; } // for good means: out of this one. Of trash and spam, too, the other one is another one
static void do_destroy(const int *emails, int n, int from) {
    char c[96], where[200] = "";
    Ints go = {0};
    for (int i = 0; i < n; i++) {
        const Email *e = email_get(emails[i]);
        if (e && !in_flight(e) && !one_of_many(e, from)) vec_push(&go, emails[i]);
    }
    snprintf(c, sizeof c, "%s", go.n ? those_text(go.v, go.n) : those_text(emails, n));
    act_begin();
    if (go.n) act_hold();
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || in_flight(e)) continue;
        if (one_of_many(e, from)) { snprintf(where, sizeof where, "%s", box_said(box_get(here_of(e, from)))); leave(e, from, 0); continue; }
        EState s = state_of(e);
        s.gone = true;
        change_email(e, &s);
        state_free(&s);
    }
    if (go.n) act_end(tr("Deleted %s for good"), c); else act_end(tr("Removed %s from %s"), c, where);
    vec_free(&go);
}
static void do_junk(const int *emails, int n, bool junk) {
    const char *c = those_text(emails, n);
    act_begin();
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || in_flight(e) || (m.hot[e->id].bits & H_MINE && n > 1)) continue; // your own answers are no spam
        if (junk == email_in_role(e, ROLE_JUNK) && junk == !!(e->flags & F_JUNK)) continue;
        EState s = state_of(e);
        if (junk) s.boxes.n = 0;
        else for (int k = s.boxes.n; k-- > 0;) if (!(ROLE_BIT(box_get(s.boxes.v[k])->role) & KEPT_ROLES)) vec_del(&s.boxes, k); // a copy stays where it was put
        state_box(&s, place_for(e, junk ? ROLE_JUNK : ROLE_INBOX), true);
        if (junk) s.flags |= F_JUNK; else s.flags &= ~(u32)F_JUNK;
        s.snooze = 0;
        change_email(e, &s);
        state_free(&s);
    }
    act_end(junk ? tr("Moved %s to spam") : tr("Marked %s as not spam"), c);
}
static void do_label(const int *emails, int n, int label, bool on) {
    Label *l = label_get(label);
    if (!l) return;
    const char *c = those_text(emails, n);
    act_begin();
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || in_flight(e) || ints_has(e->labels.v, e->labels.n, label) == on) continue;
        EState s = state_of(e);
        if (on) vec_push(&s.labels, label);
        else for (int k = s.labels.n; k-- > 0;) if (s.labels.v[k] == label) vec_del(&s.labels, k);
        change_email(e, &s);
        state_free(&s);
    }
    act_end(on ? tr("Added the label %s to %s") : tr("Removed the label %s from %s"), l->name, c);
}
static void wake(Email *e, i64 at) { // back into the inbox, as new
    EState s = state_of(e);
    for (int k = s.boxes.n; k-- > 0;) if (box_get(s.boxes.v[k])->role == ROLE_SNOOZED) vec_del(&s.boxes, k);
    state_box(&s, place_for(e, ROLE_INBOX), true);
    s.flags &= ~(u32)F_SEEN;
    s.snooze = at;
    change_email(e, &s);
    state_free(&s);
}
static void do_snooze(const int *emails, int n, i64 until) {
    const char *c = those_text(emails, n);
    i64 now = clock_now();
    if (until && until <= now) until = 0;
    act_begin();
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || in_flight(e)) continue;
        bool asleep = email_in_role(e, ROLE_SNOOZED);
        if (!until) { if (asleep) wake(e, now); continue; }
        u32 r = m.hot[e->id].roles;
        if (!asleep && n > 1 && r & (ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_DRAFTS) | HIDDEN_ROLES)) continue;
        EState s = state_of(e);
        for (int k = s.boxes.n; k-- > 0;) if (ROLE_BIT(box_get(s.boxes.v[k])->role) & (ROLE_BIT(ROLE_INBOX) | ROLE_BIT(ROLE_ARCHIVE) | HIDDEN_ROLES)) vec_del(&s.boxes, k);
        state_box(&s, place_for(e, ROLE_SNOOZED), true);
        s.flags &= ~(u32)F_JUNK;
        s.snooze = until;
        change_email(e, &s);
        state_free(&s);
    }
    act_end(until ? tr("Snoozed %s") : tr("Brought back %s"), c);
}
static void do_mute(const int *emails, int n, bool on) {
    const char *c = those_text(emails, n);
    act_begin();
    set_flag(emails, n, F_MUTED, on);
    for (int i = 0; on && i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || !email_in_role(e, ROLE_INBOX)) continue;
        EState s = state_of(e);
        state_box(&s, box_role(e->account, ROLE_INBOX)->id, false);
        state_box(&s, place_for(e, ROLE_ARCHIVE), true);
        change_email(e, &s);
        state_free(&s);
    }
    act_end(on ? tr("Muted %s") : tr("Unmuted %s"), c);
}

// ── Asking first ────────────────────────────────────────────────
static void try_out(Deed d, const int *v, int n, int to, int from) { // the deed itself, with nothing behind it
    switch (d) {
    case DEED_ARCHIVE: do_archive(v, n, from); return;
    case DEED_DELETE: do_delete(v, n, from); return;
    case DEED_DESTROY: do_destroy(v, n, from); return;
    case DEED_JUNK: do_junk(v, n, true); return;
    case DEED_NOT_JUNK: do_junk(v, n, false); return;
    case DEED_SNOOZE: do_snooze(v, n, clock_now() + 86400); return;
    case DEED_WAKE: do_snooze(v, n, 0); return;
    case DEED_MUTE: do_mute(v, n, true); return;
    case DEED_UNMUTE: do_mute(v, n, false); return;
    case DEED_COPY: if (to) do_copy(v, n, to); return;
    case DEED_MOVE: if (to) { do_move(v, n, to, from); return; } break;
    case DEED_SEEN: case DEED_FLAG: break;
    }
    for (int i = 0; i < n; i++) {
        Email *e = email_get(v[i]);
        if (!e || !lent(e)) continue;
        EState s = state_of(e);
        if (d != DEED_MOVE) s.flags ^= d == DEED_SEEN ? F_SEEN : F_STAR;
        else if (only_leaves(e, from)) state_box(&s, here_of(e, from), false);
        else s.boxes.n = 0; // anywhere else
        change_email(e, &s);
        state_free(&s);
    }
}
// Whether a deed may be done with a letter follows from its account, its mailboxes and its marks, and from what else is chosen of its
// conversation (do_archive). So of conversations whose letters are the same in all this two are enough: one letter alone is treated otherwise
int act_kinds(const int *emails, int n, int *out) {
    if (!any_lent(emails, n)) return 0;
    u64 *kind = xcalloc((size_t)m.n_th + 1, sizeof *kind); // by thread
    u8 *stands = xcalloc((size_t)m.n_th + 1, 1);           // 1: for others, 2: another one does
    Dict seen = {0};
    int k = 0;
#define THREAD(e) ((e)->thread > 0 && (e)->thread < m.n_th ? (e)->thread : m.n_th)
    for (int i = 0; i < n; i++) {
        const Email *e = email_get(emails[i]);
        if (!e) continue;
        const u64 is[] = {(u64)e->account, e->flags, (u64)e->snooze_until, m.hot[e->id].bits & H_MINE, in_flight(e), kind[THREAD(e)]};
        kind[THREAD(e)] = hash_bytes(e->boxes.v, (size_t)e->boxes.n * sizeof *e->boxes.v, hash_bytes(is, sizeof is, 574)) | 1;
    }
    for (int i = 0; i < n; i++) {
        const Email *e = email_get(emails[i]);
        if (!e) continue;
        u8 *s = &stands[THREAD(e)];
        const int had = *s ? 0 : dict_get(&seen, kind[THREAD(e)]);
        if (!*s) *s = had < 2 ? 1 : 2, dict_set(&seen, kind[THREAD(e)], had + 1);
        if (*s == 1) out[k++] = e->id;
    }
#undef THREAD
    dict_free(&seen);
    free(kind), free(stands);
    return k;
}
int act_allowed(Deed d, int *emails, int n, int to, int from, MayNot *why) {
    if (why) *why = (MayNot){0};
    if (!any_lent(emails, n)) return n;
    trial.on = true, trial.no.n = 0, missing = ROLE_NONE;
    try_out(d, emails, n, to, from);
    trial.on = false, missing = ROLE_NONE;
    if (why && trial.no.n) *why = trial.why, why->n = trial.no.n;
    int may = 0;
    Ints rest = {0};
    for (int i = 0; i < n; i++) if (trial.no.n && dict_get(&trial.is, dict_of(emails[i]))) vec_push(&rest, emails[i]); else emails[may++] = emails[i];
    for (int i = 0; i < rest.n; i++) emails[may + i] = rest.v[i];
    vec_free(&rest);
    dict_free(&trial.is);
    return may;
}
// The deed is done on all of them, since what one letter is may decide about another (is there anything in the inbox, or only what
// one has sent?); change_email leaves out those that may not. Its name counts the others
static int ask_first(Deed d, const int *emails, int n, int to, int from) {
    MayNot no;
    allowed.n = 0;
    for (int i = 0; i < n; i++) vec_push(&allowed, emails[i]);
    allowed.n = act_allowed(d, allowed.v, n, to, from, &no);
    may_be = no.n ? &allowed : NULL; // nearly always all of them
    if (no.n && left_alone.n) left_alone.n += no.n; else if (no.n) left_alone = no;
    return allowed.n;
}
#define DO(deed, to, from, what) do { if (ask_first(deed, emails, n, to, from)) { counting = true; what; counting = false; } } while (0)
void act_flag(const int *emails, int n, u32 flag, bool on) { DO(flag == F_SEEN ? DEED_SEEN : DEED_FLAG, 0, 0, do_flag(emails, n, flag, on)); }
void act_label(const int *emails, int n, int label, bool on) { DO(DEED_FLAG, 0, 0, do_label(emails, n, label, on)); }
void act_mute(const int *emails, int n, bool on) { DO(on ? DEED_MUTE : DEED_UNMUTE, 0, 0, do_mute(emails, n, on)); }
void act_snooze(const int *emails, int n, i64 until) { DO(until > clock_now() ? DEED_SNOOZE : DEED_WAKE, 0, 0, do_snooze(emails, n, until)); }
void act_junk(const int *emails, int n, bool junk) { DO(junk ? DEED_JUNK : DEED_NOT_JUNK, 0, 0, do_junk(emails, n, junk)); }
void act_copy(const int *emails, int n, int box) { DO(DEED_COPY, box, 0, do_copy(emails, n, box)); }
void act_move(const int *emails, int n, int box) { act_move_from(emails, n, box, 0); }
void act_move_from(const int *emails, int n, int box, int from) { DO(DEED_MOVE, box, from, do_move(emails, n, box, from)); }
void act_archive(const int *emails, int n) { act_archive_from(emails, n, 0); }
void act_archive_from(const int *emails, int n, int from) { DO(DEED_ARCHIVE, 0, from, do_archive(emails, n, from)); }
void act_delete(const int *emails, int n, int from) { DO(DEED_DELETE, 0, from, do_delete(emails, n, from)); }
void act_destroy(const int *emails, int n, int from) { DO(DEED_DESTROY, 0, from, do_destroy(emails, n, from)); }
void act_trash(const int *emails, int n) {
    bool all = true;
    for (int i = 0; i < n; i++) all &= !email_live(emails[i]) || only_in_trash(m.em[emails[i]]);
    if (all) act_destroy(emails, n, 0); else act_delete(emails, n, 0);
}

// ── Blocked senders ─────────────────────────────────────────────
static Vec(char *) blocked;
static Ints blocked_ids; // for the undo history
static int block_last;
static int block_at(const char *a) {
    for (int i = 0; i < blocked.n; i++) if (str_ieq(blocked.v[i], a)) return i;
    return -1;
}
bool is_blocked(const char *address) {
    if (!blocked.n || !address || !*address) return false;
    const char *at = strrchr(address, '@');
    return block_at(address) >= 0 || (at && block_at(at) >= 0); // "@shop.example" blocks everybody there
}
int blocked_count(void) { return blocked.n; }
const char *blocked_at(int i) { return i >= 0 && i < blocked.n ? blocked.v[i] : NULL; }
static void *kblock_get(int id) { for (int i = 0; i < blocked.n; i++) if (blocked_ids.v[i] == id) return blocked.v[i]; return NULL; }
static void *kblock_copy(const void *p) { return xstrdup(p); }
static void kblock_put(int id, const void *from, const void *to) {
    (void)from;
    int at = 0;
    while (at < blocked.n && blocked_ids.v[at] < id) at++;
    bool have = at < blocked.n && blocked_ids.v[at] == id;
    if (have && !to) { after_frame(free, blocked.v[at]); vec_del(&blocked, at); vec_del(&blocked_ids, at); }
    if (!have && to) {
        vec_push(&blocked, NULL); vec_push(&blocked_ids, 0);
        memmove(blocked.v + at + 1, blocked.v + at, (size_t)(blocked.n - 1 - at) * sizeof *blocked.v);
        memmove(blocked_ids.v + at + 1, blocked_ids.v + at, (size_t)(blocked_ids.n - 1 - at) * sizeof *blocked_ids.v);
        blocked.v[at] = xstrdup(to);
        blocked_ids.v[at] = id;
    }
    keep(KEEP_BLOCKED);
    rules_changed(); // the server sorts them out too
    touch(CH_SETTINGS);
}
const KindInfo kind_block = {kblock_get, kblock_copy, free, kblock_put};
void act_block(const char *address, bool on) {
    if (!address || !*address || (on && is_mine(address)) || (block_at(address) >= 0) == on) return;
    char *a = xstrdup(address);
    const MayNot told = left_alone;
    act_begin();
    change(K_BLOCK, on ? ++block_last : blocked_ids.v[block_at(a)], on ? a : NULL);
    for (int i = 1; on && i < m.n_em; i++) {
        Email *e = email_get(i);
        if (e && email_in_role(e, ROLE_INBOX) && e->from.n && str_ieq(e->from.v[0].email, a)) act_junk(&i, 1, true);
    }
    act_end(on ? tr("Blocked %s") : tr("Unblocked %s"), a);
    left_alone = told; // letters of somebody else that stay where they are are not worth a word here
    free(a);
}
void block_reset(void) {
    for (int i = 0; i < blocked.n; i++) after_frame(free, blocked.v[i]);
    vec_free(&blocked); vec_free(&blocked_ids);
    block_last = 0;
}
void blocked_save(JW *w) {
    jw_key(w, "blocked");
    jw_arr(w);
    for (int i = 0; i < blocked.n; i++) jw_str(w, blocked.v[i]);
    jw_end_arr(w);
}
void blocked_replace(const Json *j) {
    for (int i = 0; i < blocked.n; i++) after_frame(free, blocked.v[i]);
    blocked.n = blocked_ids.n = 0;
    blocked_load(j);
}
void blocked_load(const Json *j) {
    for (const Json *b = json_get(j, "blocked") ? json_get(j, "blocked")->child : NULL; b; b = b->next)
        if (b->type == J_STR && *b->str && block_at(b->str) < 0) { vec_push(&blocked, xstrdup(b->str)); vec_push(&blocked_ids, ++block_last); }
}

// ── Leaving lists, receipts ─────────────────────────────────────
typedef struct { void (*done)(bool ok, const char *text, void *user); void *user; char *url; bool said; } Unsub;
static void unsub_done(bool ok, const char *err, void *user) {
    Unsub *u = user;
    char t[768], why[160];
    snprintf(why, sizeof why, "%s", err ? err : "");
    for (size_t n = strlen(why); n && why[n - 1] == '.';) why[--n] = 0;
    if (ok) snprintf(t, sizeof t, "%s", tr("Unsubscribed. A few more letters may still come in the next days."));
    else if (!*why) snprintf(t, sizeof t, "%s", tr("The sender's server did not answer. Try the link in the letter, or block the sender."));
    else snprintf(t, sizeof t, tr("The sender did not accept it: %s. Try the link in the letter, or block the sender."), why);
    if (u->done) u->done(ok, t, u->user);
    free(u->url); free(u);
}
static void unsub_demo(void *user) { unsub_done(true, NULL, user); }
// The first address of a kind in "<mailto:…>, <https://…>"
static char *unsub_url(const char *header, const char *scheme) {
    for (const char *s = header; s && *s;) {
        const char *a = strchr(s, '<'), *b = a ? strchr(a, '>') : NULL;
        if (!b) return str_istarts(s, scheme) ? xstrndup(s, strcspn(s, " ,\r\n")) : NULL;
        if (str_istarts(a + 1, scheme)) return xstrndup(a + 1, (size_t)(b - a - 1));
        s = b + 1;
    }
    return NULL;
}
// The letter goes out in the user's name with one click, and a stranger wrote it: one
// recipient, and no words but those that such a letter is made of
static bool harmless(const char *s) {
    static const char *const words[] = {"unsub", "leave", "remove", "signoff", "opt-out", "optout", "opt out"};
    if (!s || strlen(s) > 120 || strpbrk(s, "\r\n")) return false;
    for (int i = 0; i < COUNT(words); i++) if (str_ifind(s, words[i])) return true;
    return !strpbrk(s, " \t"); // a single word: some code of the list
}
void act_unsubscribe(int id, void (*fn)(bool ok, const char *text, void *user), void *user) {
    Email *e = email_get(id);
    if (!e || !e->list_unsub) { if (fn) fn(false, tr("This letter does not say how to unsubscribe. You can block the sender instead."), user); return; }
    char *web = unsub_url(e->list_unsub, "https://"), *mail = unsub_url(e->list_unsub, "mailto:");
    Unsub *u = xcalloc(1, sizeof *u);
    u->done = fn; u->user = user;
    if (m.demo) loop_timer(0.6, unsub_demo, u);
    else if (web && e->list_unsub_post) { u->url = xstrdup(web); engine_post(web, "List-Unsubscribe=One-Click", unsub_done, u); }
    else if (mail) {
        Draft d = {0};
        draft_mailto(mail, &d);
        d.account = e->account;
        d.plain = true;
        set_str(&d.html, NULL);
        addrs_free(&d.cc);
        addrs_free(&d.bcc);
        while (d.to.n > 1) { d.to.n--; free(d.to.v[d.to.n].name); free(d.to.v[d.to.n].email); }
        if (!d.subject || !*d.subject || !harmless(d.subject)) set_str(&d.subject, "unsubscribe");
        if (!d.text || !*d.text || !harmless(d.text)) set_str(&d.text, "unsubscribe");
        mail_send(&d, 0);
        draft_free(&d);
        unsub_done(true, NULL, u);
    } else {
        free(u);
        if (fn) fn(false, tr("The sender only offers a web page for this. Use the unsubscribe link in the letter."), user);
    }
    free(web); free(mail);
}
void act_read_receipt(int id, bool send) {
    Email *e = email_get(id);
    if (!e || !(e->flags & F_MDN_ASKED)) return;
    if (send) receipt_send(e);
    Op *k = op_new(OP_KEYWORDS, e->account);
    op_id(k, &k->jids, &k->n, e->account, e->jid);
    op_word(k, &k->add, &k->n_add, "$mdnsent");
    send_op(k);
    email_begin(e, true);
    e->flags &= ~(u32)F_MDN_ASKED;
    email_end(e, true);
}

// ── Time: what comes back on its own ────────────────────────────
typedef struct { int account; char *subject, *to, *sent_jid; i64 after, at; } Remind;
static Vec(Remind) reminds;
static int time_timer;
static i64 time_next;

static void remind_free(Remind *r) { free(r->subject); free(r->to); free(r->sent_jid); }
void remind_add(int account, const char *subject, const char *to, i64 after, i64 at) {
    vec_push(&reminds, ((Remind){account, xstrdup(subject), xstrdup(to), NULL, after, at}));
    keep(KEEP_TIMES);
    times_plan();
}
void remind_forget(int account, const char *subject, i64 after) {
    for (int i = reminds.n; i-- > 0;)
        if (reminds.v[i].account == account && reminds.v[i].after == after && str_eq(reminds.v[i].subject, subject)) { remind_free(&reminds.v[i]); vec_del(&reminds, i); keep(KEEP_TIMES); }
}
void times_email(Email *e) {
    if (e->snooze_until && email_in_role(e, ROLE_SNOOZED) && !lent(e)) times_note(e->snooze_until);
    // The letter that waits for an answer turns up in Sent
    if (!(m.hot[e->id].bits & H_MINE) || e->flags & F_DRAFT || !e->to.n || email_local(e)) return;
    for (int i = 0; i < reminds.n; i++) {
        Remind *r = &reminds.v[i];
        if (r->sent_jid || r->account != e->account || e->date < r->after - 120 || !str_eq(r->subject, e->subject) || !str_ieq(r->to, e->to.v[0].email)) continue;
        r->sent_jid = xstrdup(e->jid);
        keep(KEEP_TIMES);
        return;
    }
}
static bool answered(const Email *sent) {
    const TNode *t = &m.th[sent->thread];
    for (int i = 0; i < t->n; i++) {
        const Hot *h = &m.hot[thread_ids(t)[i]];
        if (!(h->bits & H_MINE) && m.em[thread_ids(t)[i]]->date > sent->date) return true;
    }
    return false;
}
static void times_due(void *user) { (void)user; time_timer = 0; times_check(); }
void times_note(i64 at) {
    if (time_timer && at >= time_next) return;
    if (time_timer) loop_cancel(time_timer);
    // At most an hour at a time: the clock may be set, the machine may sleep
    time_next = at;
    time_timer = loop_timer((double)CLAMP(at - clock_now(), 0, 3600) + 0.05, times_due, NULL);
}
void times_plan(void) {
    if (time_timer) loop_cancel(time_timer);
    time_timer = 0;
    i64 next = 0;
    for (int i = 1; i < m.n_em; i++)
        if (m.hot[i].bits & H_LIVE && m.hot[i].roles & ROLE_BIT(ROLE_SNOOZED) && m.em[i]->snooze_until && !lent(m.em[i]) && (!next || m.em[i]->snooze_until < next)) next = m.em[i]->snooze_until;
    for (int i = 0; i < reminds.n; i++) if (!next || reminds.v[i].at < next) next = reminds.v[i].at;
    if (next) times_note(next);
}
void times_check(void) {
    i64 now = clock_now();
    for (int i = 1; i < m.n_em; i++) {
        if (!(m.hot[i].bits & H_LIVE) || !(m.hot[i].roles & ROLE_BIT(ROLE_SNOOZED))) continue;
        Email *e = m.em[i];
        if (!e->snooze_until || e->snooze_until > now || lent(e)) continue; // what somebody else has put off, his own program brings back
        wake(e, e->snooze_until);
        if (m.on_new && m.ready) m.on_new(e, m.new_user);
    }
    for (int i = reminds.n; i-- > 0;) {
        Remind *r = &reminds.v[i];
        if (r->at > now) continue;
        Email *e = r->sent_jid ? model_find(r->account, r->sent_jid) : NULL;
        if (!e && now < r->at + 7 * 86400) { r->at = now + 600; continue; } // not here yet
        if (e && email_live(e->id) && !answered(e)) { wake(e, r->at); if (m.on_new && m.ready) m.on_new(e, m.new_user); }
        remind_free(r);
        vec_del(&reminds, i);
        keep(KEEP_TIMES);
    }
    times_plan();
}
void times_reset(void) {
    if (time_timer) loop_cancel(time_timer);
    time_timer = 0;
    for (int i = 0; i < reminds.n; i++) remind_free(&reminds.v[i]);
    vec_free(&reminds);
}
void times_save(JW *w) {
    jw_key(w, "reminders");
    jw_arr(w);
    for (int i = 0; i < reminds.n; i++) {
        Remind *r = &reminds.v[i];
        jw_obj(w);
        jw_kint(w, "account", r->account); jw_kstr(w, "subject", r->subject); jw_kstr(w, "to", r->to); jw_kint(w, "after", r->after); jw_kint(w, "at", r->at);
        if (r->sent_jid) jw_kstr(w, "sent", r->sent_jid);
        jw_end_obj(w);
    }
    jw_end_arr(w);
}
void times_load(const Json *j) {
    for (const Json *r = json_get(j, "reminders") ? json_get(j, "reminders")->child : NULL; r; r = r->next) {
        bool there = false;
        for (int i = 0; i < reminds.n; i++) there |= reminds.v[i].after == json_int(r, "after", 0) && str_eq(reminds.v[i].subject, json_str(r, "subject"));
        if (!there) vec_push(&reminds, ((Remind){(int)json_int(r, "account", 0), str_line(xstrdup(json_str(r, "subject"))), str_line(xstrdup(json_str(r, "to"))),
                                     json_str(r, "sent") ? xstrdup(json_str(r, "sent")) : NULL, json_int(r, "after", 0), json_int(r, "at", 0)}));
    }
}
