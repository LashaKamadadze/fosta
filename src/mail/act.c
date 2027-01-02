// Actions: applied here at once, told to the engine as ops, and remembered so
// that they can be taken back and done again. An action is a list of changes,
// each with the thing before and after; undoing puts the first back.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include "base/loop.h"
#include <math.h>

typedef struct { Kind kind; int id; void *before, *after; bool quiet, idle; } Change; // quiet: see act_quiet; idle: done again it was not done (into_nobody), so there is nothing of it to take back
struct Action {
    char *name;
    Vec(Change) changes;
    bool hold;        // its ops wait, as they cannot be taken back
    Vec(Op *) held;
    int timer;
    int apart;        // so many of its changes were done apart (act_adopt)
    bool simple;      // all of them: it may be taken back in pieces as well
};
typedef Vec(Action *) Actions;
static Actions done, undone;
static Action *cur;
static int depth;
static u32 acts_ended; // so many that count
bool act_restoring, act_quiet;
static bool sending; // inside an action or its reversal: ops are gathered
static bool undoing;
static struct { bool on; Ints no; bool *is; MayNot why; } trial; // a deed that is only asked for: nothing is begun, made or changed
static bool counting;      // a deed is asked for by a person: its name counts what may be changed
static Ints allowed;       // these
static const Ints *may_be; // or NULL: all of them
static bool lent(const Email *e) { const Account *a = account_get(e->account); return a && a->parent; } // it lies with somebody else
static struct { Vec(Op *) ops; Vec(u64) keys; } batch;
enum { MAX_UNDO = 200 };
static const double HOLD = 12; // seconds in which even a deletion can be undone

// ── Emails as things that change ────────────────────────────────
static Email *met_as(int email);
EState state_of(const Email *e) {
    EState s = {.flags = e->flags, .snooze = e->snooze_until, .gone = !email_live(e->id) && !met_as(e->id), .thread = m.th[e->thread].hash};
    for (int i = 0; i < e->boxes.n; i++) if (box_get(e->boxes.v[i])) vec_push(&s.boxes, e->boxes.v[i]); // not one that is being deleted, see act_box_gone: an Undo puts the letter back into it
    for (int i = 0; i < e->labels.n; i++) vec_push(&s.labels, e->labels.v[i]);
    return s;
}
void state_free(EState *s) { vec_free(&s->boxes); vec_free(&s->labels); }
static int home_of(const EState *s) { const Mailbox *b = s->boxes.n ? box_get(s->boxes.v[0]) : NULL; return b ? b->account : 0; } // the account in which it lies: that of its mailboxes; 0: in none
void state_box(EState *s, int box, bool on) {
    for (int i = 0; i < s->boxes.n; i++) if (s->boxes.v[i] == box) { if (!on) vec_del(&s->boxes, i); return; }
    if (on && box) vec_push(&s->boxes, box);
}
static EState *state_copy(const EState *s) {
    EState *c = xcalloc(1, sizeof *c);
    c->flags = s->flags; c->snooze = s->snooze; c->gone = s->gone; c->thread = s->thread;
    for (int i = 0; i < s->boxes.n; i++) vec_push(&c->boxes, s->boxes.v[i]);
    for (int i = 0; i < s->labels.n; i++) vec_push(&c->labels, s->labels.v[i]);
    return c;
}
static bool state_eq(const EState *a, const EState *b) {
    return a->flags == b->flags && a->snooze == b->snooze && a->gone == b->gone && ints_eq(a->boxes.v, a->boxes.n, b->boxes.v, b->boxes.n) &&
           ints_eq(a->labels.v, a->labels.n, b->labels.v, b->labels.n);
}
static bool state_is(const Email *e, const EState *s) { // state_eq(state_of(e), s), and nothing is allocated: asked of each of 100,000
    if (e->flags != s->flags || e->snooze_until != s->snooze || email_live(e->id) == s->gone || !ints_eq(e->labels.v, e->labels.n, s->labels.v, s->labels.n)) return false;
    int n = 0;
    for (int i = 0; i < e->boxes.n; i++) if (box_get(e->boxes.v[i]) && (n >= s->boxes.n || e->boxes.v[i] != s->boxes.v[n++])) return false;
    return n == s->boxes.n;
}
static bool set_eq(const int *a, int na, const int *b, int nb) {
    if (na != nb) return false;
    for (int i = 0; i < na; i++) if (!ints_has(b, nb, a[i])) return false;
    return true;
}

// What an action keeps of its letters. When 100,000 are archived nearly all were the same before and are the same after, so those that are alike keep it together, counted.
// Not the thread, which is another one for each: only where the letter goes to another account has it to be known
typedef struct { EState s; int held; } Kept;
static Kept *kept_last[8]; // the last ones, for the next to find
static EState *kept_as(const Email *e) { // as it is now, where one of the last ones was just so. NULL: none was
    for (int i = 0; i < COUNT(kept_last); i++) if (kept_last[i] && state_is(e, &kept_last[i]->s)) return kept_last[i]->held++, &kept_last[i]->s;
    return NULL;
}
static void kept_drop(Kept *k) { if (k && !--k->held) state_free(&k->s), free(k); }
static EState *state_kept(EState s, bool crosses) { // takes what it holds
    if (!crosses) s.thread = 0;
    for (int i = 0; !crosses && i < COUNT(kept_last); i++) {
        Kept *k = kept_last[i];
        if (!k || k->s.thread || !state_eq(&k->s, &s)) continue;
        state_free(&s);
        k->held++;
        return &k->s;
    }
    Kept *k = xmalloc(sizeof *k);
    *k = (Kept){s, 1};
    if (crosses) return &k->s;
    static int next;
    kept_drop(kept_last[next]);
    kept_last[next] = k, k->held++;
    next = (next + 1) % COUNT(kept_last);
    return &k->s;
}

// One op for all emails that change in the same way
static int batch_op(Op *o, int account, const char *jid) { // which of them it is in
    u64 key = (u64)o->type * 1000003u + (u64)o->account;
    for (int i = 0; i < o->n_add; i++) key = key * 31 + hash_str(o->add[i]);
    for (int i = 0; i < o->n_remove; i++) key = key * 37 + hash_str(o->remove[i]) + 1;
    for (int i = 0; i < batch.ops.n; i++)
        if (batch.keys.v[i] == key && batch.ops.v[i]->type == o->type && batch.ops.v[i]->account == o->account) { op_id(batch.ops.v[i], &batch.ops.v[i]->jids, &batch.ops.v[i]->n, account, jid); op_free(o); return i; }
    op_id(o, &o->jids, &o->n, account, jid);
    vec_push(&batch.ops, o);
    vec_push(&batch.keys, key);
    return batch.ops.n - 1;
}
// Something moves to another account: what this same action has just told the old one about it is not needed there, and
// if the move fails it has to be as it was
static void alike_forget(void);
void batch_forget(int account, const char *jid) {
    alike_forget(); // the places in batch are others now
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
    alike_forget();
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
static void ops_out(Op *const *ops, int n) {
    if (n && !m.demo) engine_push_all(ops, n);
    for (int i = 0; m.demo && i < n; i++) demo_push(ops[i]);
}
static u32 group_next(void) { static u32 last; return last = last ? last + 1 : (u32)clock_now(); } // not one of the run before: ops wait over a restart
// Two people become one: the one that stays goes first, and only when the server has taken that the others may go (engine_push_all). Else, where it was deleted elsewhere meanwhile, or the
// server refuses it, there would be neither of them (960)
// back: such a merge is taken back. Then those that are made anew come first, and the one takes his lines out only when they are there: else a server that makes nobody would leave them nowhere (970)
static bool simple; // what is done now is many small things: nobody goes into anybody
static void batch_people(bool back) {
    int one = -1, others = 0;
    #define CARD(i) str_eq(batch.ops.v[i]->kind, "ContactCard")
    #define OTHER(o) (back ? (o)->type == OP_PUT && !(o)->n && !(o)->from : (o)->type == OP_DEL)
    for (int i = 0; !simple && i < batch.ops.n; i++) {
        const Op *o = batch.ops.v[i];
        if (!CARD(i)) continue;
        others += OTHER(o);
        if (o->type == OP_PUT && o->n && o->group && !(back && str_eq(o->json, "{}"))) one = one == -1 ? i : -2; // {}: he had nothing of theirs
    }
    const u32 g = others && one >= 0 ? group_next() : 0;
    for (int i = 0; i < batch.ops.n; i++) if (CARD(i)) batch.ops.v[i]->group = OTHER(batch.ops.v[i]) || (back ? i == one : batch.ops.v[i]->n > 0) ? g : 0;
    for (int i = batch.ops.n; (!g || back) && i-- > 0;) {
        Op *o = batch.ops.v[i];
        if (!CARD(i) || o->group) continue;
        if (o->type == OP_DEL) free(o->json), o->json = NULL;
        else if (o->n && str_eq(o->json, "{}")) { op_free(o); vec_del(&batch.ops, i); vec_del(&batch.keys, i); }
    }
    #undef CARD
    #undef OTHER
    if (!g) return;
    if (back) { // the last one: undone in the other order he stands behind them already, and only what was not wanted has gone
        for (int i = 0; i < batch.ops.n; i++) if (batch.ops.v[i]->group == g && batch.ops.v[i]->n) one = i;
        Op *last = batch.ops.v[one];
        memmove(batch.ops.v + one, batch.ops.v + one + 1, (size_t)(batch.ops.n - 1 - one) * sizeof *batch.ops.v);
        batch.ops.v[batch.ops.n - 1] = last;
        return;
    }
    Op *first = batch.ops.v[one];
    memmove(batch.ops.v + 1, batch.ops.v, (size_t)one * sizeof *batch.ops.v);
    batch.ops.v[0] = first; // the keys are no longer asked for
}
static void batch_group(void) { // where a gesture changes both the mailbox and a keyword, the server takes both or neither
    bool words = false, places = false;
    for (int i = 0; i < batch.ops.n; i++) words |= batch.ops.v[i]->type == OP_KEYWORDS, places |= batch.ops.v[i]->type == OP_BOXES;
    if (!words || !places) return;
    const u32 last = group_next();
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
        for (int k = i + 1; a->type == OP_PUT && a->n == 1 && !a->temp && !a->apart && str_eq(a->kind, "CalendarEvent") && k < batch.ops.n; k++) {
            Op *b = batch.ops.v[k];
            if (b->n != 1 || b->account != a->account || !str_eq(b->jids[0], a->jids[0])) continue;
            char *both = b->type == OP_PUT && !b->temp && !b->apart && str_eq(b->kind, a->kind) ? patches_joined_json(a->json, b->json) : NULL;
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
static bool batch_back; // what is ordered now takes something back
static void batch_out(Action *hold) {
    people_settled();
    alike_forget();
    sending = false;
    batch_group();
    batch_people(batch_back);
    batch_series();
    if (hold) for (int i = 0; i < batch.ops.n; i++) vec_push(&hold->held, batch.ops.v[i]);
    else ops_out(batch.ops.v, batch.ops.n);
    batch.ops.n = batch.keys.n = 0;
}
static Op *words_op(const Email *e, const EState *a, const EState *b) { // what is different in its keywords
    u32 on = b->flags & ~a->flags, off = a->flags & ~b->flags;
    Op *k = op_new(OP_KEYWORDS, e->account);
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
    return k;
}
static int aimed; // the mailbox into which the person is moving letters just now
// What the letter before went through: of 100,000 that are archived nearly all go the same way, and into the same two ops
static struct { bool known; EState a, b; int account, aimed, places, words; } alike; // places, words: which of batch.ops, -1: none
static void alike_forget(void) { if (alike.known) state_free(&alike.a), state_free(&alike.b); alike.known = false; }
static bool as_before(const Email *e, const EState *a, const EState *b) {
    #define EQ(x, y) ints_eq((x).v, (x).n, (y).v, (y).n)
    if (!alike.known || alike.account != e->account || alike.aimed != aimed || (a->flags ^ b->flags) != (alike.a.flags ^ alike.b.flags) || (b->flags & ~a->flags) != (alike.b.flags & ~alike.a.flags) ||
        a->snooze != alike.a.snooze || b->snooze != alike.b.snooze || !EQ(a->boxes, alike.a.boxes) || !EQ(b->boxes, alike.b.boxes) || !EQ(a->labels, alike.a.labels) || !EQ(b->labels, alike.b.labels)) return false;
    #undef EQ
    for (int k = 0; k < 2; k++) { const int at = k ? alike.words : alike.places; if (at >= 0) op_id(batch.ops.v[at], &batch.ops.v[at]->jids, &batch.ops.v[at]->n, e->account, e->jid); }
    return true;
}
static void email_ops(const Email *e, const EState *a, const EState *b) {
    if (str_starts(e->jid, "out:")) return; // only shown here
    if (!b->gone && as_before(e, a, b)) return;
    alike_forget();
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
    Op *k = words_op(e, a, b), *x = op_new(OP_BOXES, e->account);
    for (int i = 0; i < b->boxes.n; i++) {
        Mailbox *t = box_get(b->boxes.v[i]);
        if (t && (t->id == aimed || !ints_has(a->boxes.v, a->boxes.n, t->id))) op_id(x, &x->add, &x->n_add, t->account, t->jid); // also when it lies there already: somebody may be taking it out just now
    }
    for (int i = 0; i < a->boxes.n; i++) {
        Mailbox *t = box_get(a->boxes.v[i]);
        if (t && !ints_has(b->boxes.v, b->boxes.n, t->id)) op_id(x, &x->remove, &x->n_remove, t->account, t->jid);
    }
    alike.places = alike.words = -1;
    if (x->n_add || x->n_remove) alike.places = batch_op(x, e->account, e->jid); else op_free(x);
    if (k->n_add || k->n_remove) alike.words = batch_op(k, e->account, e->jid); else op_free(k);
    EState *was = state_copy(a), *is = state_copy(b);
    alike.a = *was, alike.b = *is, alike.account = e->account, alike.aimed = aimed, alike.known = true;
    free(was); free(is);
}
// ── Into another account ────────────────────────────────────────
// The letter is shown there at once and is the same one for whoever has it open; on the servers it goes over by an order of the new account (OP_BRING), and lies where it was until that is done
typedef struct { int email, account; char *jid; EState was; } Away; // these are on their way: where the server still has them, and as what it knows them there
static Vec(Away) away;
static int away_at(int email) { for (int i = 0; i < away.n; i++) if (away.v[i].email == email) return i; return -1; }
static void away_drop(int i) { if (i < 0) return; free(away.v[i].jid); state_free(&away.v[i].was); vec_del(&away, i); }
static char *how_json(const Email *e, const EState *a, const Op *words) {
    JW w = {0};
    jw_obj(&w);
    if (e->message_id && *e->message_id) jw_kstr(&w, "mid", e->message_id);
    jw_kstr(&w, "subject", e->subject ? e->subject : "");
    jw_kint(&w, "size", (i64)e->size); jw_kint(&w, "date", e->date);
    jw_key(&w, "boxes"); jw_arr(&w);
    for (int i = 0; a && i < a->boxes.n; i++) { const Mailbox *b = box_get(a->boxes.v[i]); if (b) jw_str(&w, b->jid); }
    jw_end_arr(&w);
    jw_key(&w, "on"); jw_arr(&w); for (int i = 0; i < words->n_add; i++) jw_str(&w, words->add[i]); jw_end_arr(&w);
    jw_key(&w, "off"); jw_arr(&w); for (int i = 0; i < words->n_remove; i++) jw_str(&w, words->remove[i]); jw_end_arr(&w);
    jw_end_obj(&w);
    return w.b.p;
}
static Op *bring_op(const Email *e, const EState *a, const EState *b, const Mailbox *into, bool copy) { // e: where it lies; a: as it is there
    Op *o = op_new(OP_BRING, into->account), *words = words_op(e, a, b);
    op_id(o, &o->add, &o->n_add, into->account, into->jid);
    op_moves(o, e->account, e->jid);
    o->temp = temp_next(), o->copy = copy;
    o->json = how_json(e, copy ? NULL : a, words);
    op_free(words);
    return o;
}
// The very same letter lay there already, and stands for both. This one is not shown any more, but Undo still knows it: it makes a copy of the other one where this one came from
typedef struct { int email, account; char *jid; } Met;
static Vec(Met) met;
static int met_at(int email) { for (int i = 0; i < met.n; i++) if (met.v[i].email == email) return i; return -1; }
static Email *met_as(int email) { const int i = met_at(email); Email *e = i < 0 ? NULL : model_find(met.v[i].account, met.v[i].jid); return e && email_live(e->id) ? e : NULL; }
static void met_drop(int i) { if (i < 0) return; free(met.v[i].jid); vec_del(&met, i); }
static void meets(Email *e, Email *twin, const char *jid) {
    char none[24];
    if (!twin) { // it has not been told of yet
        twin = email_twin(e, e->account, jid, 0);
        email_begin(twin, true);
        twin->boxes.n = 0;
        for (int i = 0; i < e->boxes.n; i++) vec_push(&twin->boxes, e->boxes.v[i]);
        email_end(twin, true);
    }
    if (email_live(e->id)) email_hide(e, true);
    snprintf(none, sizeof none, "=%d", e->id);
    email_jid(e, none);
    vec_push(&met, ((Met){e->id, twin->account, xstrdup(jid)}));
}
static void email_crosses(Email *e, const EState *now, const EState *to) {
    const Mailbox *into = box_get(to->boxes.v[0]);
    const bool live = email_live(e->id);
    EState from = *now, as = {0};
    Away old = {0};
    const int at = away_at(e->id), k = met_at(e->id);
    const Email *twin = met_as(e->id);
    if (live) email_hide(e, true);
    if (twin) from = as = state_of(twin);
    if (at >= 0) { // it has not gone yet: that is called off, and it goes from where it still lies, or stays there
        old = away.v[at];
        vec_del(&away, at);
        char *jid = act_restoring ? xstrdup(old.jid) : engine_move_back(e->account, "Email", e->jid, old.account);
        if (jid) from = old.was, email_rehome(e, old.account, jid, old.was.thread);
        free(jid);
    }
    if (into->account != e->account) {
        const u64 thread = to->thread && to->thread != now->thread ? to->thread : thread_there(from.thread, into->account);
        if (m.demo) email_rehome(e, into->account, e->jid, thread);
        else {
            Op *o = bring_op(twin ? twin : e, &from, to, into, twin != NULL);
            char *ref = temp_ref(o->temp);
            EState *was = twin ? NULL : state_copy(&from);
            if (was) vec_push(&away, ((Away){e->id, e->account, xstrdup(e->jid), *was}));
            free(was);
            email_rehome(e, into->account, ref, thread);
            send_op(o);
            free(ref);
        }
    } else {
        const int to_be = aimed;
        aimed = 0; // it has never left that mailbox: there is nothing to say about it
        email_ops(e, &from, to);
        aimed = to_be;
    }
    e->boxes.n = e->labels.n = 0;
    for (int i = 0; i < to->boxes.n; i++) { const Mailbox *b = box_get(to->boxes.v[i]); if (b && b->account == e->account) vec_push(&e->boxes, b->id); }
    for (int i = 0; i < to->labels.n; i++) vec_push(&e->labels, to->labels.v[i]);
    e->flags = to->flags;
    e->snooze_until = to->snooze;
    if (live || twin) email_hide(e, false);
    met_drop(k);
    if (to->snooze && !lent(e)) times_note(to->snooze);
    free(old.jid); state_free(&old.was); state_free(&as);
}
void act_letter_here(int temp, const char *jid, bool theirs) {
    char *ref = temp_ref(temp);
    Email *e = NULL;
    for (int i = 0; !e && i < m.accounts.n; i++) e = model_find(m.accounts.v[i]->id, ref);
    free(ref);
    if (!e) return; // it has gone on, or an earlier run wanted a copy
    Email *twin = model_find(e->account, jid);
    away_drop(away_at(e->id));
    if (theirs) { meets(e, twin, jid); return; }
    if (twin) email_drop(twin);
    email_jid(e, jid);
    if (e->body != BODY_NONE) engine_want_body(e); // its files have other names there
}
// What did not go over is said once for all of a gesture
typedef struct { int account, n; bool copy, gone; char *subject, *why; } Stays; // gone: it is not where it was either: somebody has deleted it
static Vec(Stays) staying;
static int stays_timer;
static void stays_say(void *user) {
    (void)user;
    stays_timer = 0;
    for (int i = 0; i < staying.n; i++) {
        Stays *s = &staying.v[i];
        char t[1024];
        const char *subject = s->subject && *s->subject ? s->subject : tr("(no subject)");
        if (s->n == 1) snprintf(t, sizeof t, s->copy ? tr("“%.200s” could not be copied to this account. %.500s") : s->gone ? tr("“%.200s” could not be moved to this account. %.500s") : tr("“%.200s” could not be moved to this account and is still where it was. %.500s"), subject, s->why);
        else snprintf(t, sizeof t, s->copy ? tr("%d letters could not be copied to this account. %.500s") : s->gone ? tr("%d letters could not be moved to this account. %.500s") : tr("%d letters could not be moved to this account and are still where they were. %.500s"), s->n, s->why);
        account_say(account_of(s->account), t);
        free(s->subject); free(s->why);
    }
    vec_free(&staying);
}
char **model_words(const Email *e, Arena *arena, int *n) {
    char **v = arena_alloc(arena, (size_t)(32 + e->labels.n) * sizeof *v);
    *n = 0;
    for (u32 f = 1; f && f <= F_IMPORTANT; f <<= 1) if (e->flags & f && kw_of_flag(f)) v[(*n)++] = (char *)kw_of_flag(f);
    for (int i = 0; i < e->labels.n; i++) { const Label *l = label_get(e->labels.v[i]); if (l) v[(*n)++] = arena_strndup(arena, l->keyword, strlen(l->keyword)); }
    return v;
}
void model_letter_copied(int email, int account, const char *jid, char *const *boxes, int n, char *const *kw, int n_kw) {
    const Email *e = email_known(email);
    if (!e) return;
    Email *c = email_twin(e, account, jid, 0);
    email_begin(c, true);
    c->boxes.n = 0;
    for (int i = 0; i < n; i++) vec_push(&c->boxes, model_box(account, boxes[i])->id);
    model_keywords(c, (const char *const *)kw, n_kw);
    email_end(c, true);
}
bool act_staying(int account) { bool any = false; for (int i = 0; i < staying.n; i++) any |= staying.v[i].account == account; return any; } // that is said in a moment
void act_letter_back(const Op *o, const char *why) {
    char *ref = temp_ref(o->temp);
    Email *e = model_find(o->account, ref);
    for (int i = 0; !e && i < away.n; i++) if (away.v[i].account == o->account && str_eq(away.v[i].jid, ref)) e = email_known(away.v[i].email); // it was to go on from there: now it does not
    free(ref);
    const bool gone = *o->from_jid == '#';
    if (gone && !e && !o->copy) return; // the step before this one has said it. A copy that an earlier run has ordered is only not shown, and nobody has said a word about it
    Arena arena = {0};
    const Json *how = json_parse(&arena, o->json, strlen(o->json));
    int k = 0;
    while (k < staying.n && !(staying.v[k].account == o->account && staying.v[k].copy == o->copy && staying.v[k].gone == gone)) k++;
    if (k == staying.n) vec_push(&staying, ((Stays){.account = o->account, .copy = o->copy, .gone = gone, .subject = json_str(how, "subject") ? xstrdup(json_str(how, "subject")) : NULL, .why = xstrdup(why ? why : "")}));
    staying.v[k].n++;
    if (!stays_timer) stays_timer = loop_timer(.4, stays_say, NULL);
    const int at = e ? away_at(e->id) : -1;
    if (!e) { arena_free(&arena); return; }
    if (o->copy || gone || !account_of(o->from) || model_find(o->from, o->from_jid)) { away_drop(at); email_drop(e); arena_free(&arena); return; }
    const bool live = email_live(e->id);
    if (live) email_hide(e, true);
    email_rehome(e, o->from, o->from_jid, at >= 0 ? away.v[at].was.thread : jid_hash(o->from + 0x10000, o->from_jid));
    const Json *in = json_get(how, "boxes");
    e->boxes.n = 0;
    for (const Json *b = in && in->type == J_ARR ? in->child : NULL; b; b = b->next) { const int id = b->type == J_STR ? model_box_id(o->from, b->str) : 0; if (box_get(id)) vec_push(&e->boxes, id); }
    arena_free(&arena);
    if (at >= 0) e->flags = away.v[at].was.flags, e->snooze_until = away.v[at].was.snooze;
    away_drop(at);
    if (live || !act_gone(e->id)) email_hide(e, false); // the engine tells once more how it is there
}

static void email_turn(Email *e, const EState *now, const EState *to) { // now: what it is
    if (state_eq(now, to)) return;
    if (!to->gone && home_of(to) && home_of(to) != e->account) { email_crosses(e, now, to); return; }
    email_ops(e, now, to);
    if (to->gone != now->gone && to->gone) email_hide(e, true);
    bool counted = email_live(e->id);
    if (counted) email_begin(e, true);
    e->labels.n = 0;
    for (int i = e->boxes.n; i-- > 0;) if (box_get(e->boxes.v[i])) vec_del(&e->boxes, i); // one that is not there just now stays, see state_of
    for (int i = 0; i < to->boxes.n; i++) if (box_get(to->boxes.v[i])) vec_push(&e->boxes, to->boxes.v[i]);
    for (int i = 0; i < to->labels.n; i++) vec_push(&e->labels, to->labels.v[i]);
    e->flags = to->flags;
    bool timed = e->snooze_until != to->snooze;
    e->snooze_until = to->snooze;
    if (counted) email_end(e, true);
    if (!to->gone && now->gone) email_hide(e, false);
    if (timed && to->snooze && !lent(e)) times_note(to->snooze);
}
static void email_become(Email *e, const EState *to) {
    EState now = state_of(e);
    email_turn(e, &now, to);
    state_free(&now);
}
static void merge_ids(Ints *cur_ids, const Ints *from, const Ints *to) {
    for (int i = cur_ids->n; i-- > 0;) if (ints_has(from->v, from->n, cur_ids->v[i]) && !ints_has(to->v, to->n, cur_ids->v[i])) vec_del(cur_ids, i);
    for (int i = 0; i < to->n; i++) if (!ints_has(from->v, from->n, to->v[i]) && !ints_has(cur_ids->v, cur_ids->n, to->v[i])) vec_push(cur_ids, to->v[i]);
}
static const Ints *coming; // mailboxes that the same action brings back: only while it is asked what Undo can do
static bool box_there(int id) { return box_get(id) || (coming && ints_has(coming->v, coming->n, id)); }
// Another computer has put the letter somewhere else since a: that was later, and stands. Carried over as well it would lie in two mailboxes, in the trash and in the inbox (1020)
static bool moved_on(const EState *now, const EState *a, const EState *b) {
    if (set_eq(a->boxes.v, a->boxes.n, b->boxes.v, b->boxes.n)) return false; // it was not about that
    bool put = false, any = false; // put: into a mailbox that it is to leave again; without one it was only taken out of some
    for (int i = 0; i < a->boxes.n; i++) {
        const bool goes = !ints_has(b->boxes.v, b->boxes.n, a->boxes.v[i]), is = ints_has(now->boxes.v, now->boxes.n, a->boxes.v[i]);
        if (goes && is) return false;
        put |= goes, any |= is;
    }
    return now->boxes.n && a->boxes.n && (put || !any);
}
// What the letter is to be: only the difference from a to b is carried over, whatever else has changed it since. False: it would lie in
// no mailbox, since that one is gone, and so it stays as it is
static bool email_merged(EState *now, const EState *a, const EState *b) {
    if (state_eq(now, a)) { const u64 thread = b->thread ? b->thread : now->thread; state_free(now); EState *c = state_copy(b); *now = *c; now->thread = thread; free(c); }
    else {
        const bool on = moved_on(now, a, b); // with what belongs to the place
        const u32 junk = now->flags & F_JUNK;
        now->flags = (now->flags & ~(a->flags & ~b->flags)) | (b->flags & ~a->flags);
        if (on) now->flags = (now->flags & ~(u32)F_JUNK) | junk;
        else merge_ids(&now->boxes, &a->boxes, &b->boxes);
        merge_ids(&now->labels, &a->labels, &b->labels);
        if (set_eq(now->boxes.v, now->boxes.n, b->boxes.v, b->boxes.n)) { now->boxes.n = 0; for (int i = 0; i < b->boxes.n; i++) vec_push(&now->boxes, b->boxes.v[i]); }
        if (now->snooze == a->snooze && !on) now->snooze = b->snooze;
        if (now->gone == a->gone) now->gone = b->gone;
    }
    const int home = home_of(b);
    if (home && now->boxes.n && ints_has(now->boxes.v, now->boxes.n, b->boxes.v[0])) { // into another account it goes whole
        for (int i = now->boxes.n; i-- > 0;) { const Mailbox *x = box_get(now->boxes.v[i]); if (x && x->account != home) vec_del(&now->boxes, i); }
        if (home_of(a) != home) now->thread = b->thread;
    }
    for (int i = now->boxes.n; i-- > 0;) if (!box_there(now->boxes.v[i])) vec_del(&now->boxes, i);
    return now->gone || now->boxes.n || !b->boxes.n;
}
static bool plainly(const Email *e, const EState *a, const EState *b) { // it is still as a says, and has only to become b: nothing to be merged, no other account, no mailbox that is gone
    if (!state_is(e, a) || (a->boxes.n && home_of(a) != e->account) || (b->boxes.n && home_of(b) != e->account)) return false;
    for (int i = 0; i < b->boxes.n; i++) if (!box_get(b->boxes.v[i])) return false;
    return true;
}
static void kemail_put(int id, const void *from, const void *to) {
    if (id >= m.n_em || !m.em[id] || !to) return;
    const Email *same = met_as(id);
    if (same && home_of(to) == same->account) id = same->id; // what was done to it there
    if (from && plainly(m.em[id], from, to)) { email_turn(m.em[id], from, to); return; }
    EState now = state_of(m.em[id]);
    const EState *a = from, *b = to;
    // What waited for its Undo has not been sent. If the letter has changed all the same, a sync has brought it as the server has it: so it is right, but for being hidden
    if (act_restoring && now.boxes.n && !set_eq(now.boxes.v, now.boxes.n, a->boxes.v, a->boxes.n)) now.gone = b->gone, email_become(m.em[id], &now);
    else if (email_merged(&now, a, b)) email_become(m.em[id], &now);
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
// A copy in another account: made, taken back and made again. Each time it is another letter there
typedef struct { int of, box, email; bool on; } Twin; // its number is the place here and 1
static Vec(Twin) twins;
static void *ktwin_get(int id) { static char here_; return id > 0 && id <= twins.n && twins.v[id - 1].on ? &here_ : NULL; }
static void *ktwin_copy(const void *p) { (void)p; return xstrdup(""); }
static void ktwin_put(int id, const void *from, const void *to) {
    (void)from;
    Twin *t = &twins.v[id - 1];
    if (t->on == (to != NULL)) return;
    t->on = to != NULL;
    if (!to) {
        Email *c = email_get(t->email);
        if (met_at(t->email) >= 0) met_drop(met_at(t->email)), email_drop(email_known(t->email)); // nothing was made
        if (!c) return;
        away_drop(away_at(c->id));
        EState s = state_of(c);
        s.gone = true;
        email_become(c, &s);
        state_free(&s);
        email_drop(c);
        return;
    }
    const Email *e = email_get(t->of);
    const Mailbox *b = box_get(t->box);
    t->on = e && b;
    if (!t->on) return;
    EState a = state_of(e), s = state_of(e);
    if (b->role != ROLE_JUNK) s.flags &= ~(u32)F_JUNK;
    if (b->role != ROLE_SNOOZED) s.snooze = 0;
    int at = away_at(e->id); // on its way itself: from where it still lies, but not back to there
    Email src = *e;
    if (at >= 0 && away.v[at].account == b->account) at = -1;
    if (at >= 0) src.account = away.v[at].account, src.jid = away.v[at].jid;
    Op *o = bring_op(&src, at >= 0 ? &away.v[at].was : &a, &s, b, true);
    char *ref = temp_ref(o->temp);
    Email *c = email_twin(e, b->account, ref, b->id);
    email_begin(c, true);
    c->flags = s.flags, c->snooze_until = s.snooze;
    email_end(c, true);
    t->email = c->id;
    if (m.demo) { char jid[40]; snprintf(jid, sizeof jid, "demo-copy-%s", ref + 1); email_jid(c, jid); }
    send_op(o);
    free(ref);
    state_free(&a); state_free(&s);
}
static const KindInfo kind_twin = {ktwin_get, ktwin_copy, free, ktwin_put};
static void twin_make(const Email *e, int box) {
    vec_push(&twins, ((Twin){.of = e->id, .box = box}));
    change(K_TWIN, twins.n, "");
}
static void *kemail_copy(const void *p) { EState *c = state_copy(p), s = *c; free(c); return state_kept(s, true); }
static void kemail_free(void *p) { kept_drop(p); } // an EState is what a Kept begins with
static const KindInfo kind_email = {NULL, kemail_copy, kemail_free, kemail_put};
static const KindInfo *const KINDS[K_KINDS] = {[K_EMAIL] = &kind_email, [K_BOX] = &kind_box, [K_LABEL] = &kind_label, [K_TEMPLATE] = &kind_template,
    [K_RULE] = &kind_rule, [K_CONTACT] = &kind_contact, [K_EVENT] = &kind_event, [K_CALENDAR] = &kind_calendar, [K_BLOCK] = &kind_block, [K_SAVED] = &kind_saved, [K_IMPORT] = &kind_import, [K_TWIN] = &kind_twin};

// ── What somebody else's mailbox allows ─────────────────────────
static May bad(MayNot *why, May may, const Mailbox *b, Role role, int account) {
    if (why) *why = (MayNot){1, may, b ? b->id : 0, account, role};
    return may;
}
static bool enters(const Mailbox *b) { const Account *a = account_of(b->account); return !a || (!a->readonly && (!a->parent || b->may_add)); }
static May refused(const Email *e, const EState *now, const EState *to, MayNot *why) {
    const Account *acc = account_get(e->account);
    const u32 flags = now->flags ^ to->flags;
    const int there = home_of(to);
    if (acc && acc->readonly && !state_eq(now, to)) return bad(why, MAY_NOT_MARK, now->boxes.n ? box_get(now->boxes.v[0]) : NULL, ROLE_NONE, e->account);
    for (int i = 0; i < now->boxes.n && lent(e); i++) { // in one's own accounts only reading is asked
        const Mailbox *b = box_get(now->boxes.v[i]);
        if (b && !b->may_remove && (to->gone || !ints_has(to->boxes.v, to->boxes.n, b->id))) return bad(why, MAY_NOT_LEAVE, b, ROLE_NONE, e->account);
    }
    if (to->gone || !acc) return MAY;
    for (int i = 0; i < to->boxes.n; i++) {
        const Mailbox *b = box_get(to->boxes.v[i]);
        if (b && !ints_has(now->boxes.v, now->boxes.n, b->id) && !enters(b)) return bad(why, MAY_NOT_ENTER, b, ROLE_NONE, b->account);
    }
    if (there && there != e->account) return MAY; // its marks are changed on the way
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
    const bool many = a->changes.n > 1000; // then what they were goes a little at a time
    for (int i = 0; i < a->changes.n; i++) {
        Change *c = &a->changes.v[i];
        if (purge && c->kind == K_EMAIL && c->after && ((EState *)c->after)->gone) email_purge(c->id);
        void *of[] = {c->before, c->after};
        for (int k = 0; k < 2; k++) if (of[k] && many) after_frame(KINDS[c->kind]->free, of[k]); else if (of[k]) KINDS[c->kind]->free(of[k]);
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
    ops_out(a->held.v, a->held.n);
    a->held.n = 0;
    for (int i = 0; i < done.n; i++) if (done.v[i] == a) { vec_del(&done, i); break; }
    action_free(a, true);
}
// Something is moved that an action still holds back: a letter is taken out of the trash just after its mailbox was deleted. Sent at once, the older order would come last and count,
// and the letter lie in the trash again (1028). So this one waits behind that one, for as long
static bool moves(const Change *c) {
    const EState *a = c->before, *b = c->after;
    return c->kind == K_BOX || (c->kind == K_EMAIL && a && b && (a->gone != b->gone || !set_eq(a->boxes.v, a->boxes.n, b->boxes.v, b->boxes.n)));
}
static bool behind_held(const Action *now) {
    Dict is = {0}; // the letters and mailboxes that wait
    #define THING(kind, id) dict_of((id) * K_KINDS + (int)(kind))
    for (int i = 0; i < done.n; i++)
        for (int k = 0; done.v[i]->hold && k < done.v[i]->changes.n; k++) { const Change *c = &done.v[i]->changes.v[k]; if (moves(c)) dict_set(&is, THING(c->kind, c->id), 1); }
    bool same = false;
    for (int k = 0; is.used && k < now->changes.n && !same; k++) {
        const Change *c = &now->changes.v[k];
        if (!moves(c)) continue;
        same = dict_get(&is, THING(c->kind, c->id));
        const EState *to = c->kind == K_EMAIL ? c->after : NULL; // also into a mailbox that is only made there
        for (int x = 0; to && x < to->boxes.n && !same; x++) same = dict_get(&is, THING(K_BOX, to->boxes.v[x]));
        if (c->kind == K_BOX && c->after && ((const Mailbox *)c->after)->parent) same |= dict_get(&is, THING(K_BOX, ((const Mailbox *)c->after)->parent)) != 0;
    }
    #undef THING
    dict_free(&is);
    return same;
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
    vec_free(&trial.no); vec_free(&allowed);
    may_be = NULL;
    drop_all(&done); drop_all(&undone);
    vec_free(&done); vec_free(&undone); vec_free(&batch.ops); vec_free(&batch.keys);
    while (away.n) away_drop(away.n - 1);
    vec_free(&away); vec_free(&twins);
    while (met.n) met_drop(met.n - 1);
    vec_free(&met);
    for (int i = 0; i < staying.n; i++) free(staying.v[i].subject), free(staying.v[i].why);
    vec_free(&staying);
    if (stays_timer) loop_cancel(stays_timer);
    stays_timer = 0;
    if (cur) action_free(cur, false);
    cur = NULL;
    for (int i = 0; i < COUNT(kept_last); i++) kept_drop(kept_last[i]), kept_last[i] = NULL;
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
    acts_ended++;
    a->simple = a->apart == a->changes.n;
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
    buf_add(&b, (char[8]){0}, 8); // room for act_imported
    a->name = b.p;
    if (!a->hold) a->hold = behind_held(a);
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
        if (!sending) people_settled();
        return;
    }
    if (c.after) { // as it turned out, with the ids it was given
        void *now = K->get(id);
        K->free(c.after);
        c.after = now ? K->copy(now) : NULL;
    }
    vec_push(&cur->changes, c);
}
void change_made(Kind k, int id, void *after) {
    if (cur) vec_push(&cur->changes, ((Change){k, id, NULL, after, act_quiet})); else KINDS[k]->free(after);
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
static void trial_no(const Email *e, MayNot why) {
    if (!trial.no.n) trial.why = why;
    if (!trial.is[e->id]) vec_push(&trial.no, e->id), trial.is[e->id] = true;
}
void change_email(Email *e, const EState *to) {
    MayNot why;
    EState *is_so = cur && !trial.on && !missing ? kept_as(e) : NULL;
    if (is_so && plainly(e, is_so, to) && !refused(e, is_so, to, &why)) { // as nearly all of 100,000
        email_turn(e, is_so, to);
        EState *then = kept_as(e);
        vec_push(&cur->changes, ((Change){K_EMAIL, e->id, is_so, then ? then : state_kept(state_of(e), false), false}));
        return;
    }
    kemail_free(is_so);
    EState was = state_of(e);
    May no = refused(e, &was, to, &why);
    if (!no && missing) no = bad(&why, MAY_NOWHERE, NULL, missing, e->account);
    missing = ROLE_NONE;
    if (trial.on) {
        if (no) trial_no(e, why);
    } else if (no) {} // act_allowed has said so before, or it is the model's own doing
    else if (!cur) { // the model's own doing: sent, but not undoable
        sending = true;
        email_turn(e, &was, to);
        batch_out(NULL);
    } else {
        email_turn(e, &was, to);
        const EState is = state_of(e);
        const bool crosses = home_of(&was) != home_of(&is);
        vec_push(&cur->changes, ((Change){K_EMAIL, e->id, state_kept(was, crosses), state_kept(is, crosses), false}));
        return;
    }
    state_free(&was);
}
bool act_gone(int id) {
    for (int i = 0; i < done.n; i++)
        for (int k = 0; done.v[i]->hold && k < done.v[i]->changes.n; k++) {
            const Change *c = &done.v[i]->changes.v[k];
            if (c->kind == K_EMAIL && c->id == id && c->after && ((const EState *)c->after)->gone) return true;
        }
    return false;
}
// The server speaks of a letter that is being moved here, and has not heard of it while that waits for second thoughts: what waits is laid over it. Else the letter would lie in the
// mailbox that was just deleted, and so nowhere on the screen, and what is done to it now would start from there (1031)
void act_held_over(Email *e) {
    for (int i = 0; i < done.n; i++)
        for (int k = 0; done.v[i]->hold && k < done.v[i]->changes.n; k++) {
            const Change *c = &done.v[i]->changes.v[k];
            const EState *a = c->before, *b = c->after;
            if (c->kind != K_EMAIL || c->id != e->id || !a || !b || a->gone || b->gone) continue;
            EState now = {.flags = e->flags, .snooze = e->snooze_until};
            for (int x = 0; x < e->boxes.n; x++) vec_push(&now.boxes, e->boxes.v[x]);
            for (int x = 0; x < e->labels.n; x++) vec_push(&now.labels, e->labels.v[x]);
            if (!moved_on(&now, a, b) && email_merged(&now, a, b)) {
                e->flags = now.flags, e->snooze_until = now.snooze, e->boxes.n = e->labels.n = 0;
                for (int x = 0; x < now.boxes.n; x++) vec_push(&e->boxes, now.boxes.v[x]);
                for (int x = 0; x < now.labels.n; x++) vec_push(&e->labels, now.labels.v[x]);
            }
            state_free(&now);
        }
}
int act_box_gone(int account, const char *jid) { const Mailbox *b = act_box_held(account, jid); return b ? b->id : 0; }
Mailbox *act_box_held(int account, const char *jid) { // the mailbox itself, as Undo would bring it back. Deleted here, and that waits for second thoughts: the server still has it
    for (int i = 0; i < done.n; i++)
        for (int k = 0; done.v[i]->hold && k < done.v[i]->changes.n; k++) {
            const Change *c = &done.v[i]->changes.v[k];
            Mailbox *b = c->kind == K_BOX && !c->after ? c->before : NULL;
            if (b && b->account == account && str_eq(b->jid, jid)) return b;
        }
    return NULL;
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
static void imported_words(int n, char out[240]) { // up to the name of the mailbox, which comes last
    if (n == 1) snprintf(out, 240, tr("Imported 1 letter into %s"), ""); else snprintf(out, 240, tr("Imported %d letters into %s"), n, "");
}
// Not all of an import came: its name says how many did, and where none did there is nothing to take back. In place, for views know an action by the address of its name
void act_imported(int id, int less) {
    Actions *l[] = {&done, &undone};
    for (int k = 0; k < 2; k++) for (int i = 0; i < l[k]->n; i++) {
        Action *a = l[k]->v[i];
        bool its = false, only = true, counted = true;
        for (int c = 0; c < a->changes.n; c++) {
            const Change *x = &a->changes.v[c];
            its |= x->kind == K_IMPORT && x->id == id, only &= x->kind == K_IMPORT, counted &= x->kind != K_IMPORT || import_counted(x->id);
        }
        if (!its || !counted) continue;
        const char *digit = a->name + strcspn(a->name, "0123456789");
        const int was = atoi(digit), now = was - less;
        if (only && now < 1) { vec_del(l[k], i); action_free(a, false); return; }
        char from[240], to[240];
        imported_words(was, from), imported_words(now, to);
        char *at = strstr(a->name, from);
        const size_t nf = strlen(from), nt = strlen(to);
        if (at && now >= 0 && nt <= nf + 8) memmove(at + nt, at + nf, strlen(at + nf) + 1), memcpy(at, to, nt);
        return;
    }
}
void act_rename_label(int from, int to) {
    Actions *l[] = {&done, &undone};
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < l[k]->n; i++)
            for (int c = 0; c < l[k]->v[i]->changes.n; c++) {
                Change *x = &l[k]->v[i]->changes.v[c];
                EState *s[] = {x->before, x->after};
                for (int j = 0; x->kind == K_EMAIL && j < 2; j++)
                    for (int b = 0; s[j] && b < s[j]->labels.n; b++) if (s[j]->labels.v[b] == from) s[j]->labels.v[b] = to;
            }
}
void act_group_begin(void) { act_begin(); }
void act_group_end(const char *what) { act_end(what ? "%s" : NULL, what); }
// What was done without a word is taken back and done again without one. Only what was made and is to go again depends on whether somebody has been told of it since: the kind knows
static bool quiet_flip(const Change *c, bool back) { return c->quiet && (!back || c->before); }
static int events_of(const Action *a, bool back) { // how many events it is about that are still there
    events_begin(back);
    for (int i = 0; i < a->changes.n; i++) {
        const Change *c = &a->changes.v[i];
        const void *from = back ? c->after : c->before, *to = back ? c->before : c->after;
        if (c->kind == K_EVENT) events_turn(c->id, from, to, quiet_flip(c, back));
        if (c->kind == K_CALENDAR && !from && to) events_calendar(c->id);
    }
    return events_ready();
}
// ── Deeds that take long ────────────────────────────────────────
// 50,000 contacts brought in, deleted, taken back or done again: a little at a time, so that the window goes on, says how far it is, and can stop it. After each piece everything is right: what
// has been done is done, here and at the server. Stopped, it goes back the way it came, and nothing of it stays. Meanwhile it stands in no history, and nothing else is taken back
typedef struct { LongDeed d; bool stopping; } Long;
static Vec(Long) longs; // the first one goes on
static int long_timer;
double act_long_piece = .008; // seconds; a test takes shorter ones, to be in the middle wherever it runs
static double long_share; // so much of the time of a piece goes into the deed itself. The rest is for what comes after it: its orders are written down, and that may take longer than the deed
static void long_turn(void *user) {
    (void)user;
    long_timer = 0;
    Long *l = &longs.v[0];
    const double from = now_s();
    const bool all = l->d.some(l->d.user, from + act_long_piece * long_share);
    long_share = CLAMP(long_share * act_long_piece / MAX(now_s() - from, act_long_piece / 4), .02, 1.);
    if (all) {
        const Long over = *l;
        vec_del(&longs, 0);
        over.d.end(over.d.user, over.stopping);
    }
    if (longs.n && !long_timer) long_timer = loop_timer(.001, long_turn, NULL);
}
void act_long(const LongDeed *d) {
    vec_push(&longs, ((Long){*d, d->stopping}));
    if (longs.n == 1) long_share = .1; // nobody knows yet
    if (!long_timer) long_timer = loop_timer(0, long_turn, NULL);
}
bool act_long_goes(float *part, int *kind, bool *stopping) {
    if (!longs.n) return false;
    if (part) *part = longs.v[0].d.part(longs.v[0].d.user);
    if (kind) *kind = longs.v[0].d.kind;
    if (stopping) *stopping = longs.v[0].stopping;
    return true;
}
void act_long_stop(void) {
    if (!longs.n || longs.v[0].stopping) return;
    longs.v[0].stopping = true;
    longs.v[0].d.stop(longs.v[0].d.user);
}
void act_long_end(void) { // at once, all of them: the program ends, or an account goes
    while (longs.n) {
        if (longs.v[0].d.back) act_long_stop();
        const Long l = longs.v[0];
        while (!l.d.some(l.d.user, INFINITY)) {}
        vec_del(&longs, 0);
        l.d.end(l.d.user, l.stopping);
    }
    if (long_timer) loop_cancel(long_timer), long_timer = 0;
}
Action *act_apart(void) { return xcalloc(1, sizeof(Action)); }
void act_enter(Action *a) { cur = a, depth = 1, sending = simple = true; }
void act_leave(void) { cur = NULL, depth = 0; batch_out(NULL); simple = false; }
void act_adopt(Action *a) { // what was done apart is part of what is done now
    cur->apart += a->changes.n;
    for (int i = 0; i < a->changes.n; i++) vec_push(&cur->changes, a->changes.v[i]);
    a->changes.n = 0;
    action_free(a, false);
}
int act_size(const Action *a) { return a->changes.n; }
static bool flip_some(Action *a, bool back, int *at, double until) { // at: so many are taken back (done again) already. true: all of them
    sending = simple = true;
    undoing = batch_back = back;
    for (int n = 0; *at < a->changes.n && (!n++ || now_s() < until); ++*at) {
        const Change *c = &a->changes.v[back ? a->changes.n - 1 - *at : *at];
        act_quiet = quiet_flip(c, back);
        KINDS[c->kind]->put(c->id, back ? c->after : c->before, back ? c->before : c->after);
        act_quiet = false;
    }
    batch_out(NULL);
    undoing = batch_back = simple = false;
    return *at >= a->changes.n;
}
bool act_revert(Action *a, double until) { // the newest first. true: nothing of it is left, and a is gone
    while (a->changes.n) {
        int at = 0, had = a->changes.n;
        const bool all = flip_some(a, true, &at, until);
        for (int i = 0; i < at; i++) { Change *c = &a->changes.v[had - 1 - i]; if (c->before) KINDS[c->kind]->free(c->before); if (c->after) KINDS[c->kind]->free(c->after); }
        a->changes.n = had - at;
        if (!all) return false;
    }
    action_free(a, false);
    return true;
}
typedef struct { Action *a; bool back, turned; int at, place; u32 ended; FlipFn then; } Flip; // turned: stopped, it goes the other way; place: where it stood
static Flip *flipping;
static bool flip_some_back(Flip *f, double until);
static bool flip_on(void *user, double until) { Flip *f = user; return f->turned ? flip_some_back(f, until) : flip_some(f->a, f->back, &f->at, until); }
static bool flip_some_back(Flip *f, double until) { // of f->at that were done, the last first
    int at = f->a->changes.n - f->at; // from the other end the others have been done already
    const bool all = flip_some(f->a, !f->back, &at, until);
    f->at = f->a->changes.n - at;
    return all;
}
static void flip_stop(void *user) { ((Flip *)user)->turned = true; }
static float flip_part(void *user) { const Flip *f = user; return (float)f->at / (float)MAX(f->a->changes.n, 1); }
static void flip_end(void *user, bool stopped) {
    Flip *f = user;
    flipping = NULL;
    char *name = xstrdup(f->a->name ? f->a->name : "");
    Actions *l = f->back == stopped ? &done : &undone; // where it stands now
    if (l == &undone && f->ended != acts_ended) action_free(f->a, false); // something else was done meanwhile: as always, nothing can be done again then
    else {
        vec_push(l, f->a);
        for (int i = l->n - 1; stopped && i > f->place; i--) l->v[i] = l->v[i - 1], l->v[i - 1] = f->a;
    }
    if (f->then) f->then(f->back, stopped, name);
    free(name);
    free(f);
}
bool act_flip_long(bool back, FlipFn then) {
    Actions *from = back ? &done : &undone;
    Action *a = from->n ? from->v[from->n - 1] : NULL;
    if (flipping) return true; // still at it
    if (!a || cur || !a->simple || a->hold) return false;
    int photos = 0;
    for (int i = 0; i < a->changes.n; i++) if (a->changes.v[i].kind == K_CONTACT) { const Contact *c = back ? a->changes.v[i].before : a->changes.v[i].after; photos += c && c->photo; }
    if (!contacts_many(a->changes.n, photos)) return false;
    Flip *f = flipping = xcalloc(1, sizeof *f);
    *f = (Flip){.a = a, .back = back, .place = --from->n, .ended = acts_ended, .then = then};
    act_long(&(LongDeed){.some = flip_on, .stop = flip_stop, .part = flip_part, .end = flip_end, .user = f, .kind = back ? LONG_UNDO : LONG_REDO});
    return true;
}
// Two who become one again, and the one they go into has been deleted elsewhere meanwhile: what the others hold would go nowhere, and they after it. So they stay, and nothing of it is done
static bool into_nobody(const Action *a, bool back) {
    bool goes = false, gone = false;
    for (int i = 0; i < a->changes.n && !back && !a->simple; i++) {
        const Change *c = &a->changes.v[i];
        if (c->kind != K_CONTACT || !c->before) continue;
        goes |= !c->after && contact_get(contact_as_now(c->id));
        gone |= c->after && !((const Contact *)c->after)->is_group && !contact_get(contact_as_now(c->id));
    }
    return goes && gone;
}
static bool flip(Actions *from, Actions *to, bool back, char *what, int max) {
    if (!from->n || cur || flipping) return false;
    Action *a = from->v[--from->n];
    sending = true;
    act_restoring = a->hold && back;
    undoing = back;
    bool events = events_of(a, back) > 0;
    const bool nobody = into_nobody(a, back);
    for (int i = 0; i < a->changes.n; i++) {
        Change *c = &a->changes.v[back ? a->changes.n - 1 - i : i];
        if (c->idle || (nobody && c->kind == K_CONTACT)) { c->idle = !back; continue; }
        for (int k = 8; k <= 16 && i + k < a->changes.n; k += 8) { // see letters_ahead
            const Change *next = &a->changes.v[back ? a->changes.n - 1 - i - k : i + k];
            if (next->kind == K_EMAIL) letter_ahead(next->id, k == 8), __builtin_prefetch(next->before), __builtin_prefetch(next->after);
        }
        if (c->kind == K_EVENT) { if (events) events_do(), events = false; continue; } // all of them where the first one stands: after a calendar that comes back, before one that goes
        act_quiet = quiet_flip(c, back);
        KINDS[c->kind]->put(c->id, back ? c->after : c->before, back ? c->before : c->after);
        act_quiet = false;
    }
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
    batch_back = back;
    batch_out(a->hold && !back ? a : NULL);
    batch_back = false;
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
    return a && events_of(a, back) ? events_weigh() : HEARS_NOBODY;
}
const char *act_last(void) { return done.n ? done.v[done.n - 1]->name : NULL; }
bool act_stuck(MayNot *why) {
    const Action *a = done.n ? done.v[done.n - 1] : NULL;
    MayNot no;
    const void *same[2] = {0};
    int same_in = 0; // the account. What is refused follows from it and from what the letter was and is to be: of 100,000 that are alike one is asked
    for (int i = 0; a && !a->hold && i < a->changes.n; i++) { // as the rights are now
        const Change *c = &a->changes.v[i];
        if (c->kind == K_EMAIL && c->before && c->before == same[0] && c->after == same[1] && c->id < m.n_em && m.hot[c->id].account == same_in) continue;
        if (c->kind == K_IMPORT && import_stuck(c->id, why)) return true;
        const Email *e = c->kind == K_EMAIL && c->before && c->after && c->id < m.n_em ? m.em[c->id] : NULL;
        if (e && refused(e, c->after, c->before, why ? why : &no)) return true;
        if (e) same[0] = c->before, same[1] = c->after, same_in = e->account;
    }
    return false;
}
void act_forget(bool back) {
    Actions *l = back ? &done : &undone;
    Action *a = l->n ? l->v[l->n - 1] : NULL;
    if (a && back && a->hold) loop_cancel(a->timer), commit(a); // what waited for it need not wait any longer
    else if (a) action_free(l->v[--l->n], false);
}
NotBack act_lost(bool back) { // of what Undo or Redo would do now
    const Actions *l = back ? &done : &undone;
    const Action *a = l->n ? l->v[l->n - 1] : NULL;
    NotBack lost = {0};
    Ints boxes = {0};
    Dict seen = {0}, people = {0};
    bool some = false;
    for (int i = 0; a && i < a->changes.n; i++) if (a->changes.v[i].kind == K_BOX && (back ? a->changes.v[i].before : a->changes.v[i].after)) vec_push(&boxes, a->changes.v[i].id);
    coming = &boxes;
    for (int i = 0; a && i < a->changes.n; i++) {
        const Change *c = &a->changes.v[i];
        const void *from = back ? c->after : c->before, *to = back ? c->before : c->after;
        if (c->kind == K_EVENT) continue;
        if (c->kind == K_CONTACT && from && to && !contact_get(c->id)) { // it stays gone (869), unless the same action brings it back
            bool comes = dict_get(&people, dict_of(c->id));
            for (int k = 0; k < a->changes.n && !comes; k++) comes = a->changes.v[k].kind == K_CONTACT && a->changes.v[k].id == c->id && !(back ? a->changes.v[k].after : a->changes.v[k].before);
            if (!comes) { dict_set(&people, dict_of(c->id), 1); if (((const Contact *)to)->is_group) lost.groups++; else lost.people++; }
            continue;
        }
        if (c->kind != K_EMAIL) {
            const Mailbox *x = c->kind == K_BOX ? from : NULL, *y = c->kind == K_BOX ? to : NULL;
            if (x && y && x->read_to != y->read_to) continue; // only a note, of letters that are to come
            if (x && y && x->parent != y->parent && y->parent && !(box_get(y->parent) ? box_fits(c->id, y->parent) : box_there(y->parent))) { lost.things++; continue; } // where it lay is gone, or lies in it by now
            if (back && a->hold && y && !x && !box_get(c->id) && box_lost_there(y)) { lost.things++; continue; }
            const bool ours = c->kind == K_BOX || c->kind == K_LABEL || c->kind == K_RULE || c->kind == K_SAVED || c->kind == K_CALENDAR;
            if (ours && from && to && !KINDS[c->kind]->get(c->id)) lost.things++; else some = true;
            continue;
        }
        if (!from || !to || from == to || state_eq(from, to)) continue;
        for (int k = 8; k <= 16 && i + k < a->changes.n; k += 8) if (a->changes.v[i + k].kind == K_EMAIL) letter_ahead(a->changes.v[i + k].id, k == 8);
        const Email *e = c->id < m.n_em ? m.em[c->id] : NULL;
        if (e && plainly(e, from, to)) { some = true; continue; }
        EState now = {0}, is = {0};
        if (e) now = state_of(e), is = state_of(e);
        const bool on = e && !state_eq(&is, from) && moved_on(&is, from, to), stays = e && !email_merged(&now, from, to), same = e && on && state_eq(&now, &is);
        state_free(&now); state_free(&is);
        if (e && !stays && !same) some = true;
        if (e && !stays && !on) continue;
        if (dict_get(&seen, dict_of(c->id))) continue; // changed twice
        dict_set(&seen, dict_of(c->id), 1);
        if (on) lost.moved++; else if (e) lost.stay++; else lost.gone++;
    }
    coming = NULL;
    if (a) some |= events_of(a, back) > 0, lost.events = events_lost();
    dict_free(&people);
    lost.all = !some && lost.gone + lost.stay + lost.moved + lost.things + lost.events + lost.people + lost.groups;
    vec_free(&boxes);
    dict_free(&seen);
    return lost;
}
u64 email_place(int id) { // the mailboxes of a letter, as a number; 0: it is gone
    const Email *e = email_get(id);
    u64 h = e != NULL;
    for (int i = 0; e && i < e->boxes.n; i++) h += hash_bytes(&e->boxes.v[i], sizeof(int), 17);
    return h;
}
int act_still(int *emails, const u64 *place, int n) { // those that still lie where they lay when the person was asked about them
    int k = 0;
    for (int i = 0; i < n; i++) if (place[i] && email_place(emails[i]) == place[i]) emails[k++] = emails[i];
    return k;
}
// A letter that was not here yet when its whole mailbox was marked as read: it belongs to that action, and comes back with it
void act_joins(Email *e, const EState *to, int box) {
    Action *a = NULL;
    for (int i = done.n; !cur && !a && i-- > 0;)
        for (int k = 0; k < done.v[i]->changes.n && !a; k++) {
            const Change *c = &done.v[i]->changes.v[k];
            const Mailbox *was = c->kind == K_BOX && c->id == box ? c->before : NULL, *is = was ? c->after : NULL;
            if (is && is->read_to > was->read_to) a = done.v[i];
        }
    if (!a) { change_email(e, to); return; }
    cur = a;
    sending = true;
    change_email(e, to);
    cur = NULL;
    batch_out(NULL);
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
    bool *may = xcalloc((size_t)m.n_em + 1, sizeof *may); // by id: there may be 100,000
    for (int i = 0; i < may_be->n; i++) if (email_live(may_be->v[i])) may[may_be->v[i]] = true;
    for (int i = 0; i < n; i++) if (email_live(emails[i]) && may[emails[i]]) vec_push(&v, emails[i]);
    const char *out = count_text(v.v, v.n);
    vec_free(&v);
    free(may);
    return out;
}

// ── The actions ─────────────────────────────────────────────────
static bool set_flag(const int *emails, int n, u32 flag, bool on) {
    bool any = false;
    for (int i = 0; i < n; i++) {
        letters_ahead(emails, i, n);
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
// Of what somebody shares the server may still refuse some: they lie in a mailbox of the owner's that nobody here can see (465). So no number is said
static const char *marked_text(const int *emails, int n) {
    const char *c = those_text(emails, n);
    return n > 1 && any_lent(emails, n) && !str_eq(c, tr("1 conversation")) ? tr("the letters") : c;
}
static const Ints *read_whole; // mailboxes that are marked as read with all that is still to be fetched
static void do_flag(const int *emails, int n, u32 flag, bool on) {
    const char *c = marked_text(emails, n);
    act_begin();
    // A star or pin on a conversation sits on its newest letter; taking it off clears them all
    if (on && flag & (F_STAR | F_PINNED) && n > 1) {
        int *newest = xcalloc((size_t)m.n_th + 1, sizeof *newest); // of each conversation: there may be 100,000
        for (int i = 0; i < n; i++) {
            letters_ahead(emails, i, n);
            if (!email_live(emails[i])) continue;
            int *is = &newest[m.hot[emails[i]].thread];
            const Email *a = m.em[emails[i]], *b = email_get(*is);
            if (!b || a->date > b->date || (a->date == b->date && a->id > b->id)) *is = a->id;
        }
        Ints those = {0};
        for (int i = 0; i < n; i++) if (email_live(emails[i]) && newest[m.hot[emails[i]].thread] == emails[i]) vec_push(&those, emails[i]);
        free(newest);
        set_flag(those.v, those.n, flag, true);
        vec_free(&those);
    } else set_flag(emails, n, flag, on);
    for (int i = 0; read_whole && i < read_whole->n; i++) {
        Mailbox t = *box_get(read_whole->v[i]);
        t.read_to = t.read_down = clock_now();
        for (int e = 1; e < m.n_em; e++) if (email_live(e) && email_in(m.em[e], t.id)) t.read_down = MIN(t.read_down, m.em[e]->date);
        change(K_BOX, t.id, &t);
    }
    switch (flag) {
    case F_SEEN:
        if (!n) { act_end("%s", tr("Marked as read")); break; } // none of them is here yet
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
static bool stays_home(const Email *e) { return e->flags & F_DRAFT; } // it goes to another account when another sender is chosen in it, with all that belongs to that
bool act_crosses(int email, int box) { const Email *e = email_get(email); const Mailbox *b = box_get(box); return e && b && e->account != b->account && !stays_home(e) && !in_flight(e); }
static bool copy_there(Email *e, const Mailbox *b) { // false: it may not
    if (enters(b)) { if (!trial.on) twin_make(e, b->id); return true; }
    if (trial.on) trial_no(e, (MayNot){1, MAY_NOT_ENTER, b->id, b->account, ROLE_NONE});
    return false;
}
static const char *place_said(const Mailbox *b, bool cross) { // in which account, where that is another one
    static char out[600];
    const Account *a = cross ? account_of(b->account) : NULL;
    if (!a) return box_said(b);
    snprintf(out, sizeof out, "%.250s (%.250s)", box_said(b), a->name && *a->name ? a->name : a->email);
    return out;
}
static void do_junk(const int *emails, int n, bool junk);
static void do_archive(const int *emails, int n, int from);
static void do_delete(const int *emails, int n, int from);
static void do_move(const int *emails, int n, int box, int from) { // box: SMART_ALL_INBOXES: each into the inbox of its own account
    const Mailbox *b = box_get(box);
    const bool inbox = box == SMART_ALL_INBOXES;
    if (!b && !inbox) return;
    const Role role = inbox ? ROLE_INBOX : b->role;
    if (role == ROLE_JUNK) { do_junk(emails, n, true); return; }
    bool cross = false;
    for (int i = 0; !inbox && i < n; i++) { const Email *e = email_get(emails[i]); cross |= e && e->account != b->account; }
    if (role == ROLE_TRASH && (from || cross)) { do_delete(emails, n, from); return; }
    if (role == ROLE_ARCHIVE && !cross) { do_archive(emails, n, from); return; }
    cross = false;
    char c[96];
    // Sent letters and drafts of a conversation stay where they are, unless they are all there is
    bool others = false;
    Ints go = {0};
    for (int i = 0; i < n; i++) { Email *e = email_get(emails[i]); others |= e && !(m.hot[e->id].roles & (ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_DRAFTS))); }
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        const Mailbox *in = !e ? NULL : inbox ? box_role(e->account, ROLE_INBOX) : b;
        if (!e || in_flight(e) || (in && ((e->account != in->account && stays_home(e)) || (e->boxes.n == 1 && e->boxes.v[0] == in->id)))) continue;
        if (others && role != ROLE_TRASH && m.hot[e->id].roles & (ROLE_BIT(ROLE_SENT) | ROLE_BIT(ROLE_DRAFTS))) continue;
        vec_push(&go, e->id);
    }
    snprintf(c, sizeof c, "%s", those_text(go.v, go.n));
    act_begin();
    for (int i = 0; i < go.n; i++) {
        Email *e = m.em[go.v[i]];
        if (!inbox && e->account != b->account) {
            cross = true;
            if (!only_leaves(e, from)) put_into(e, box);
            else if (copy_there(e, b)) leave(e, from, 0); // it stays in another mailbox, and so in its account as well
            continue;
        }
        const int to = inbox ? place_for(e, ROLE_INBOX) : box;
        if (to > 0 && here_of(e, from) != to && only_leaves(e, from)) leave(e, from, to); else put_into(e, to); // a copy in a third one stays
    }
    act_end(tr("Moved %s to %s"), c, inbox ? tr("Inbox") : place_said(b, cross));
    vec_free(&go);
}
static void do_copy(const int *emails, int n, int box) {
    Mailbox *b = box_get(box);
    if (!b) return;
    const char *c = those_text(emails, n);
    bool cross = false;
    act_begin();
    for (int i = 0; i < n; i++) {
        Email *e = email_get(emails[i]);
        if (!e || in_flight(e) || email_in(e, box)) continue;
        if (e->account != b->account) { if (!stays_home(e)) cross |= copy_there(e, b); continue; }
        EState s = state_of(e);
        state_box(&s, box, true);
        change_email(e, &s);
        state_free(&s);
    }
    act_end(tr("Copied %s to %s"), c, place_said(b, cross));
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
            letters_ahead(emails, i, n);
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
        letters_ahead(emails, i, n);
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
    const char *c = marked_text(emails, n);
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
    const Email *last = NULL; // the one before. Of a mark the answer follows from the account and the mailboxes, and there may be 100,000
    bool none = false;
    for (int i = 0; i < n; i++) {
        letters_ahead(v, i, n);
        Email *e = email_get(v[i]);
        if (!e || !lent(e)) continue;
        if (d != DEED_MOVE && last && last->account == e->account && ints_eq(last->boxes.v, last->boxes.n, e->boxes.v, e->boxes.n)) { if (none) trial_no(e, trial.why); last = e; continue; }
        const int before = trial.no.n;
        EState s = state_of(e);
        if (d != DEED_MOVE) s.flags ^= d == DEED_SEEN ? F_SEEN : F_STAR;
        else if (only_leaves(e, from)) state_box(&s, here_of(e, from), false);
        else s.boxes.n = 0; // anywhere else
        change_email(e, &s);
        state_free(&s);
        none = trial.no.n > before, last = e;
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
        letters_ahead(emails, i, n);
        const Email *e = email_get(emails[i]);
        if (!e) continue;
        const u64 is[] = {(u64)e->account, e->flags, (u64)e->snooze_until, m.hot[e->id].bits & H_MINE, in_flight(e), kind[THREAD(e)]};
        kind[THREAD(e)] = hash_bytes(e->boxes.v, (size_t)e->boxes.n * sizeof *e->boxes.v, hash_bytes(is, sizeof is, 574)) | 1;
    }
    for (int i = 0; i < n; i++) {
        letters_ahead(emails, i, n);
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
    const Mailbox *into = to > 0 ? box_get(to) : NULL;
    if (!any_lent(emails, n) && (!into || enters(into))) return n;
    trial.on = true, trial.no.n = 0, missing = ROLE_NONE;
    trial.is = xcalloc((size_t)m.n_em + 1, sizeof *trial.is);
    try_out(d, emails, n, to, from);
    trial.on = false, missing = ROLE_NONE;
    if (why && trial.no.n) *why = trial.why, why->n = trial.no.n;
    int may = 0;
    Ints rest = {0};
    for (int i = 0; i < n; i++) if (trial.no.n && email_live(emails[i]) && trial.is[emails[i]]) vec_push(&rest, emails[i]); else emails[may++] = emails[i];
    for (int i = 0; i < rest.n; i++) emails[may + i] = rest.v[i];
    vec_free(&rest);
    free(trial.is), trial.is = NULL;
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
void act_read_all(const int *emails, int n, const Ints *boxes) {
    read_whole = boxes->n ? boxes : NULL;
    if (n) act_flag(emails, n, F_SEEN, true); else if (read_whole) do_flag(emails, 0, F_SEEN, true);
    read_whole = NULL;
}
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
    if (!have && to && block_at(to) >= 0) return; // blocked on another computer since: once is enough, or he would stay blocked when he is let in again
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
        if (e && !lent(e) && email_in_role(e, ROLE_INBOX) && e->from.n && str_ieq(e->from.v[0].email, a)) act_junk(&i, 1, true);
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
void blocked_replace(const Json *j) { // who is here already keeps his number: Undo knows him by that. They stand in the order of the numbers
    const Json *list = json_get(j, "blocked");
    for (int i = blocked.n; i-- > 0;) {
        bool stays = false;
        for (const Json *b = list ? list->child : NULL; b; b = b->next) stays |= b->type == J_STR && str_ieq(b->str, blocked.v[i]);
        if (!stays) after_frame(free, blocked.v[i]), vec_del(&blocked, i), vec_del(&blocked_ids, i);
    }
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
    char t[768], why[400];
    snprintf(why, sizeof why, "%s", err ? err : "");
    for (size_t n = strlen(why); n && why[n - 1] == '.';) why[--n] = 0;
    if (ok) snprintf(t, sizeof t, "%s", tr("Unsubscribed. A few more letters may still come in the next days."));
    else if (!*why) snprintf(t, sizeof t, "%s", tr("The sender's server did not answer. Try the link in the letter, or block the sender."));
    else snprintf(t, sizeof t, tr("Unsubscribing did not work: %s. Try the link in the letter, or block the sender."), why);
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
        draft_writes_as(e, &d); // the list knows the address it writes to, and no other one of ours
        d.plain = true;
        set_str(&d.html, NULL);
        addrs_free(&d.cc);
        addrs_free(&d.bcc);
        while (d.to.n > 1) { d.to.n--; free(d.to.v[d.to.n].name); free(d.to.v[d.to.n].email); }
        if (!d.subject || !*d.subject || !harmless(d.subject)) set_str(&d.subject, "unsubscribe");
        if (!d.text || !*d.text || !harmless(d.text)) set_str(&d.text, "unsubscribe");
        const bool goes = mail_send(&d, 0) != 0; // it may wait for a connection, and nobody knows what the list will do with it
        draft_free(&d);
        if (fn) fn(goes, goes ? tr("A letter to the list unsubscribes you. A few more may still come in the next days.") : tr("This account does not send letters. Use the unsubscribe link in the letter, or block the sender."), user);
        free(u);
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

static Vec(DueNote) dues; // of the calendar's reminders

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
static bool due_same(const DueNote *a, const DueNote *b) { return a->account == b->account && a->start == b->start && a->at == b->at && a->snoozed == b->snoozed && str_eq(a->uid, b->uid); }
static void due_add(DueNote d) { // takes the uid
    for (int i = 0; i < dues.n; i++) if (due_same(&dues.v[i], &d)) { free(d.uid); return; }
    vec_push(&dues, d);
}
void due_note(const CalEvent *e, i64 start, i64 at, bool snoozed) {
    const Calendar *c = cal_get(e->calendar);
    due_add((DueNote){c ? c->account : 0, xstrdup(e->uid ? e->uid : ""), e->recurrence, start, at, snoozed});
    keep(KEEP_TIMES);
}
int due_notes(const DueNote **out) { *out = dues.v; return dues.n; }
void due_forget(int i) {
    if (i < 0 || i >= dues.n) return;
    free(dues.v[i].uid);
    vec_del(&dues, i);
    keep(KEEP_TIMES);
}
void times_email(Email *e) {
    if (e->snooze_until && email_in_role(e, ROLE_SNOOZED) && !lent(e)) times_note(e->snooze_until);
    // The letter that waits for an answer turns up in Sent
    if (!(m.hot[e->id].bits & H_MINE) || e->flags & F_DRAFT || !e->to.n || email_local(e)) return;
    for (int i = 0; i < reminds.n; i++) {
        Remind *r = &reminds.v[i];
        if (r->sent_jid || r->account != e->account || e->date < r->after - 120 || !str_eq(r->subject, e->subject) || !str_ieq(r->to, e->to.v[0].email)) continue;
        r->sent_jid = mail_name(e);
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
        Email *e = mail_named(r->account, r->sent_jid);
        if (!e && now < r->at + 7 * 86400) { r->at = now + 600; continue; } // not here yet
        if (e && email_live(e->id) && !answered(e)) { wake(e, r->at); if (m.on_new && m.ready) m.on_new(e, m.new_user); }
        remind_free(r);
        vec_del(&reminds, i);
        keep(KEEP_TIMES);
    }
    times_plan();
}
void times_account_gone(int id) {
    for (int i = reminds.n; i-- > 0;) if (reminds.v[i].account == id) { remind_free(&reminds.v[i]); vec_del(&reminds, i); }
    for (int i = dues.n; i-- > 0;) if (dues.v[i].account == id) due_forget(i);
    keep(KEEP_TIMES);
}
void times_reset(void) {
    if (time_timer) loop_cancel(time_timer);
    time_timer = 0;
    for (int i = 0; i < reminds.n; i++) remind_free(&reminds.v[i]);
    vec_free(&reminds);
    for (int i = 0; i < dues.n; i++) free(dues.v[i].uid);
    vec_free(&dues);
}
void times_save(JW *w) {
    jw_key(w, "events");
    jw_arr(w);
    for (int i = 0; i < dues.n; i++) {
        const DueNote *d = &dues.v[i];
        jw_obj(w);
        jw_kint(w, "account", d->account); jw_kstr(w, "uid", d->uid); jw_kint(w, "day", d->day); jw_kint(w, "start", d->start); jw_kint(w, "at", d->at);
        if (d->snoozed) jw_kbool(w, "snoozed", true);
        jw_end_obj(w);
    }
    jw_end_arr(w);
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
    for (const Json *d = json_get(j, "events") ? json_get(j, "events")->child : NULL; d; d = d->next)
        if (json_str(d, "uid")) due_add((DueNote){(int)json_int(d, "account", 0), xstrdup(json_str(d, "uid")), json_int(d, "day", 0), json_int(d, "start", 0), json_int(d, "at", 0), json_bool(d, "snoozed", false)});
    for (const Json *r = json_get(j, "reminders") ? json_get(j, "reminders")->child : NULL; r; r = r->next) {
        bool there = false;
        for (int i = 0; i < reminds.n; i++) there |= reminds.v[i].after == json_int(r, "after", 0) && str_eq(reminds.v[i].subject, json_str(r, "subject"));
        if (!there) vec_push(&reminds, ((Remind){(int)json_int(r, "account", 0), str_line(xstrdup(json_str(r, "subject"))), str_line(xstrdup(json_str(r, "to"))),
                                     mail_name_read((int)json_int(r, "account", 0), json_str(r, "sent")), json_int(r, "after", 0), json_int(r, "at", 0)}));
    }
}
