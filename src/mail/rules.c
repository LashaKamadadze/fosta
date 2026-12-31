// Rules: kept here in order, given to the server as one Sieve script, and run
// here when asked to. The vacation answer, too.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include "pim/pim.h"
#include <strings.h>
#include <time.h>

// `at` orders them; Rule comes first, so that a Placed is a Rule. key: the same on every computer, which `id` is not. stamp: when it was last changed, on whichever
typedef struct { Rule r; double at; i64 stamp; char key[20]; } Placed;
static Vec(Placed *) rules;
static int rule_last;

static Placed *rule_get(int id) { for (int i = 0; i < rules.n; i++) if (rules.v[i]->r.id == id) return rules.v[i]; return NULL; }
static void *kr_get(int id) { return rule_get(id); }
static char *dup_or(const char *s) { return s ? xstrdup(s) : NULL; }
static void rule_copy(Rule *to, const Rule *r) {
    *to = (Rule){.id = r->id, .account = r->account, .name = xstrdup(r->name), .on = r->on, .any = r->any};
    for (int i = 0; i < r->ifs.n; i++) { RuleIf f = r->ifs.v[i]; f.value = dup_or(f.value); f.header = dup_or(f.header); vec_push(&to->ifs, f); }
    for (int i = 0; i < r->thens.n; i++) { RuleThen t = r->thens.v[i]; t.value = dup_or(t.value); t.there = dup_or(t.there); t.there_id = dup_or(t.there_id); vec_push(&to->thens, t); }
}
static void *kr_copy(const void *p) {
    const Placed *o = p;
    Placed *n = xmalloc(sizeof *n);
    *n = *o;
    rule_copy(&n->r, &o->r);
    return n;
}
static void rule_clear(Rule *r) {
    for (int i = 0; i < r->ifs.n; i++) { free(r->ifs.v[i].value); free(r->ifs.v[i].header); }
    for (int i = 0; i < r->thens.n; i++) { free(r->thens.v[i].value); free(r->thens.v[i].there); free(r->thens.v[i].there_id); }
    vec_free(&r->ifs); vec_free(&r->thens);
    free(r->name);
}
static void kr_free(void *p) { rule_clear(&((Placed *)p)->r); free(p); }
static void insert(Placed *n) {
    int at = rules.n;
    while (at > 0 && rules.v[at - 1]->at > n->at) at--;
    vec_push(&rules, NULL);
    memmove(rules.v + at + 1, rules.v + at, (size_t)(rules.n - 1 - at) * sizeof *rules.v);
    rules.v[at] = n;
}
static bool ifs_same(const Rule *a, const Rule *b) {
    bool same = a->ifs.n == b->ifs.n;
    for (int i = 0; same && i < a->ifs.n; i++) same = a->ifs.v[i].field == b->ifs.v[i].field && a->ifs.v[i].op == b->ifs.v[i].op && str_eq(a->ifs.v[i].value, b->ifs.v[i].value) && str_eq(a->ifs.v[i].header, b->ifs.v[i].header);
    return same;
}
static bool thens_same(const Rule *a, const Rule *b) {
    bool same = a->thens.n == b->thens.n;
    for (int i = 0; same && i < a->thens.n; i++) same = a->thens.v[i].action == b->thens.v[i].action && a->thens.v[i].box == b->thens.v[i].box && a->thens.v[i].label == b->thens.v[i].label && str_eq(a->thens.v[i].there_id, b->thens.v[i].there_id) && str_eq(a->thens.v[i].value, b->thens.v[i].value);
    return same;
}
static bool adopting;
// Another computer makes a mailbox and a rule that moves letters into it, and the rule can be here first. Until the mailbox comes the rule keeps what it is called there: without that the
// next script written here would have no place for those letters any more (952). One that does not come for so long has been deleted, and the script must not make it again (713)
static bool still_to_come(const RuleThen *t) { enum { PATIENCE = 600 }; return !t->box && t->there && llabs(clock_now() - t->there_at) < PATIENCE; }
void rules_box_here(void) {
    for (int i = 0; i < rules.n; i++)
        for (int k = 0; k < rules.v[i]->r.thens.n; k++) {
            RuleThen *t = &rules.v[i]->r.thens.v[k];
            if (!still_to_come(t) || !model_box_id(t->there_in, t->there_id)) continue;
            t->box = model_box_id(t->there_in, t->there_id);
            set_str(&t->there, NULL), set_str(&t->there_id, NULL);
            keep(KEEP_RULES);
            touch(CH_SETTINGS);
        }
}
static void old_key(char out[20], const char *name, int nth) { snprintf(out, 20, "n%016llx", (unsigned long long)(hash_str(name) + (u64)nth)); } // a rule from before there were keys: every computer makes the same one of it. nth: of those with this name
static void kr_put(int id, const void *from, const void *to) {
    Placed *live = rule_get(id);
    const Placed *f = from, *t = to;
    if (!live && f && t) return; // it was only to be changed, and is gone
    Placed now = t ? *t : (Placed){0};
    if (live && f && t) { // only what this change is about: the rest may have changed since, on another computer
        const Rule *a = &f->r, *b = &t->r, *is = &live->r;
        if (str_eq(a->name, b->name)) now.r.name = is->name;
        if (a->account == b->account) now.r.account = is->account;
        if (a->on == b->on) now.r.on = is->on;
        if (a->any == b->any) now.r.any = is->any;
        if (ifs_same(a, b)) now.r.ifs = is->ifs;
        if (thens_same(a, b)) now.r.thens = is->thens;
        if (f->at == t->at) now.at = live->at; // NOLINT: the same number, not one that was reckoned
    }
    if (live) memcpy(now.key, live->key, sizeof now.key);
    if (m.ready && !adopting) now.stamp = MAX(live ? live->stamp + 1 : 0, clock_now());
    for (int i = 0; i < rules.n; i++) if (rules.v[i] == live) { after_frame(kr_free, live); vec_del(&rules, i); break; }
    if (t) { Placed *n = kr_copy(&now); n->r.id = id; insert(n); }
    rules_changed();
    touch(CH_SETTINGS);
}
const KindInfo kind_rule = {kr_get, kr_copy, kr_free, kr_put};

// ── What an account has beside its rules ────────────────────────
// stamp: when rules, blocked senders or the vacation answer were last changed, by
// whichever device. away: the answer goes into the script with the rules, because a
// server runs one script at a time: its own VacationResponse would switch the rules off
typedef struct {
    int account; i64 stamp; bool own; Vacation away; i64 away_at; bool waiting, send; // send: what changed here has still to become an order
    char *base;               // what our part of the server's script held (its DATA) when it was last taken in: against this both sides are compared
    u64 seen, out, sent[6];   // the whole script that was taken in last; the DATA of the last order until the server shows it, and those of the orders before it
    int again; i64 again_at;  // so often it went up again by itself, since then
} Extra;
static Vec(Extra *) extras;
static void away_clear(Vacation *v) { after_frame(free, v->subject); after_frame(free, v->text); *v = (Vacation){0}; }
static void away_copy(Vacation *to, const Vacation *v) {
    Vacation n = {v->on, v->from, v->to, xstrdup(v->subject), xstrdup(v->text)};
    away_clear(to);
    *to = n;
}
static Extra *extra_of(int account) {
    for (int i = 0; i < extras.n; i++) if (extras.v[i]->account == account) return extras.v[i];
    Extra *x = xcalloc(1, sizeof *x);
    x->account = account;
    vec_push(&extras, x);
    return x;
}
static char *server_blob(const char *what, int account) { // what the engine last saw there; NULL: nothing yet
    char key[40];
    snprintf(key, sizeof key, "%s-%d", what, account);
    return m.demo ? NULL : engine_load_blob(key);
}
static bool server_away(int account, Vacation *out) { // the server's own answer, when it is switched on
    char *s = server_blob("vacation", account);
    Vacation v = {0};
    if (s) vacation_from_json(s, &v);
    free(s);
    bool on = v.on;
    if (on && out) away_copy(out, &v);
    away_clear(&v);
    return on;
}

// ── The script: ours, and what stood there before ───────────────
static const char DATA[] = "# fosta: ", BEFORE[] = "# What follows stood here before.\n";
typedef Vec(char *) Names;
static void names_free(Names *n) { for (int i = 0; i < n->n; i++) free(n->v[i]); vec_free(n); }
static void name_add(Names *n, const char *s, size_t len) {
    for (int i = 0; i < n->n; i++) if (strlen(n->v[i]) == len && !memcmp(n->v[i], s, len)) return;
    vec_push(n, xstrndup(s, len));
}
// `require` has to come before everything else in a script: collects what it names, returns what comes after. out: gets everything but these statements, to the byte
static const char *require_out(const char *s, Names *need, Buf *out) {
    const char *rest = s;
    for (;;) {
        s += strspn(s, " \t\r\n");
        if (*s == '#') { s += strcspn(s, "\n"); continue; }
        if (!strncmp(s, "/*", 2)) { const char *e = strstr(s + 2, "*/"); if (!e) return rest; s = e + 2; continue; }
        if (strncasecmp(s, "require", 7) || !strchr(" \t\r\n[\"", s[7])) return rest;
        if (out) buf_add(out, rest, (size_t)(s - rest));
        for (s += 7; *s && *s != ';';) {
            if (*s != '"') { s++; continue; }
            const char *e = strchr(s + 1, '"');
            if (!e) return rest; // nobody can read this one
            name_add(need, s + 1, (size_t)(e - s - 1));
            s = e + 1;
        }
        if (*s) s++;
        if (out) { s += *s == '\r' && s[1] == '\n'; s += *s == '\n'; } // the line went with it
        rest = s;
    }
}
static const char *after_require(const char *s, Names *need) { return require_out(s, need, NULL); }
static void without_require(const char *s, Names *need, Buf *out) { buf_str(out, require_out(s, need, out)); }
static bool blank(const char *s) { return !s || !s[strspn(s, " \t\r\n")]; }
static const char *data_line(const char *script) {
    for (const char *s = script; s && *s; s = strchr(s, '\n'), s = s ? s + 1 : NULL) if (str_starts(s, DATA)) return s + strlen(DATA);
    return NULL;
}
static void sieve_string(Buf *b, const char *s) {
    buf_ch(b, '"');
    for (; s && *s; s++) { if (*s == '"' || *s == '\\') buf_ch(b, '\\'); if (*s != '\r') buf_ch(b, *s); }
    buf_ch(b, '"');
}
static void away_write(const Vacation *v, int account, Buf *out, Names *need) {
    if (!v->on || !v->text || !*v->text) return; // the settings say: nothing is sent without a text
    name_add(need, "vacation", 8);
    int tests = 0;
    for (int i = 0; i < 2; i++) {
        time_t t = (time_t)(i ? v->to - 1 : v->from); // `to` is the moment it ends
        if (!(i ? v->to : v->from)) continue;
        struct tm tm;
        localtime_r(&t, &tm);
        long off = tm.tm_gmtoff / 60;
        name_add(need, "date", 4); name_add(need, "relational", 10);
        buf_fmt(out, "%scurrentdate :zone \"%c%02ld%02ld\" :value \"%s\" \"date\" \"%04d-%02d-%02d\"", tests++ ? ", " : "if allof (", off < 0 ? '-' : '+', labs(off) / 60, labs(off) % 60,
                i ? "le" : "ge", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    }
    if (tests) buf_str(out, ") {\n    ");
    buf_str(out, "vacation");
    if (v->subject && *v->subject) { buf_str(out, " :subject "); sieve_string(out, v->subject); }
    Account *a = account_of(account);
    if (a) {
        buf_str(out, " :addresses [");
        sieve_string(out, a->email);
        for (int i = 0; i < a->identities.n; i++) if (!str_ieq(a->identities.v[i].email, a->email)) { buf_str(out, ", "); sieve_string(out, a->identities.v[i].email); }
        buf_ch(out, ']');
    }
    buf_ch(out, ' ');
    sieve_string(out, v->text);
    buf_str(out, tests ? ";\n}\n" : ";\n");
}
static void rule_json(JW *w, const Placed *p, bool script);
static void away_json(JW *w, const Vacation *v, i64 at) {
    jw_obj(w);
    jw_kint(w, "stamp", at);
    jw_kbool(w, "on", v->on); jw_kint(w, "from", v->from); jw_kint(w, "to", v->to); jw_kstr(w, "subject", v->subject ? v->subject : ""); jw_kstr(w, "text", v->text ? v->text : "");
    jw_end_obj(w);
}
static void away_load(const Json *j, Vacation *v) {
    away_clear(v);
    *v = (Vacation){json_bool(j, "on", false), json_int(j, "from", 0), json_int(j, "to", 0), xstrdup(json_str(j, "subject")), xstrdup(json_str(j, "text"))};
}
static bool of_account(const Rule *r, int account) { return !r->account || r->account == account; }
static char *data_now(const Extra *x) { // what is here, for our other computers
    JW w = {0};
    jw_obj(&w);
    jw_kint(&w, "stamp", x->stamp);
    jw_key(&w, "rules"); jw_arr(&w);
    for (int i = 0; i < rules.n; i++) if (of_account(&rules.v[i]->r, x->account)) rule_json(&w, rules.v[i], true);
    jw_end_arr(&w);
    blocked_save(&w);
    if (x->own) { jw_key(&w, "away"); away_json(&w, &x->away, x->away_at); }
    jw_end_obj(&w);
    return w.b.p;
}
// The whole of it, as the server gets it: with everything in a comment as well, for
// our other devices and for a new start
static void script_whole(int account, const char *now, Buf *out) {
    Extra *x = extra_of(account);
    Names need = {0}, theirs = {0};
    Buf ours = {0}, before = {0}, rest = {0};
    rule_sieve(account, &ours);
    const char *body = after_require(ours.p ? ours.p : "", &need), *data = data_line(now);
    // What somebody else wrote goes on working, before our part and after it
    if (data) {
        char *head = xstrndup(now, (size_t)(data - strlen(DATA) - now));
        const char *old = strstr(data, BEFORE);
        without_require(head, &theirs, &before);
        if (old) without_require(old + strlen(BEFORE), &theirs, &rest);
        free(head);
    } else if (now && !server_away(account, NULL)) without_require(now, &theirs, &rest);
    const bool head = !blank(before.p), tail = !blank(rest.p);
    for (int i = 0; (head || tail) && i < theirs.n; i++) name_add(&need, theirs.v[i], strlen(theirs.v[i]));
    if (x->stamp || head || tail) {
        for (int i = 0; i < need.n; i++) { buf_str(out, i ? ", " : "require ["); sieve_string(out, need.v[i]); }
        if (need.n) buf_str(out, "];\n");
        if (head) buf_str(out, before.p);
        if (head && !str_ends(before.p, "\n")) buf_ch(out, '\n');
        char *is = data_now(x);
        buf_fmt(out, "%s%s\n%s\n%s", DATA, is, body, BEFORE); // also when nothing follows: another program may add something
        if (tail) buf_str(out, rest.p);
        free(is);
    }
    names_free(&need); names_free(&theirs);
    buf_free(&ours); buf_free(&before); buf_free(&rest);
}

// ── To the server, once for all changes of a moment ─────────────
static int sieve_timer;
static void server_away_off(int account) {
    Vacation off = {0};
    if (!server_away(account, &off)) return;
    off.on = false;
    Op *v = op_new(OP_VACATION, account);
    v->json = vacation_to_json(&off);
    char key[40];
    snprintf(key, sizeof key, "vacation-%d", account);
    engine_save_blob(key, v->json);
    send_op(v);
    away_clear(&off);
}
static u64 data_hash(const char *data) { return data ? hash_bytes(data, strcspn(data, "\r\n"), 1) : 1; }
static bool script_news(Extra *x, const char *now);
static void script_print(const char *script, char out[20]);
static void sieve_send(void *user) {
    (void)user;
    sieve_timer = 0;
    for (int i = 0; i < m.accounts.n; i++) {
        Account *a = m.accounts.v[i];
        if (!a->can_sieve) continue;
        Extra *x = extra_of(a->id);
        char *now = server_blob("sieve", a->id);
        if (now) x->send |= script_news(x, now);
        if (!x->send && !x->waiting) { free(now); continue; }
        x->send = false;
        x->waiting = !now && !m.demo; // there may be a script that we must not lose: once we have seen it
        if (x->waiting) continue;
        if (server_away(a->id, &x->away)) { x->own = true; x->away_at = clock_now(); server_away_off(a->id); } // switched on elsewhere: it moves in with the rules
        // Another computer may have written just this already, as when a mailbox is called otherwise and both of us hear of it: then there is nothing to send
        Buf b = {0};
        Arena arena = {0};
        const char *data = data_line(now);
        const i64 stamp = x->stamp, theirs = data ? json_int(json_parse(&arena, data, strcspn(data, "\r\n")), "stamp", 0) : 0;
        arena_free(&arena);
        if (theirs) x->stamp = theirs;
        script_whole(a->id, now, &b);
        if (theirs && str_eq(b.p, now)) { x->out = 0; keep(KEEP_RULES); buf_free(&b); free(now); continue; }
        if (theirs) {
            x->stamp = MAX(stamp, theirs + 1);
            buf_free(&b);
            b = (Buf){0};
            script_whole(a->id, now, &b);
        }
        Op *o = op_new(OP_SIEVE, a->id);
        o->name = xstrdup("fosta");
        o->json = b.p ? b.p : xstrdup("");
        script_print(now, o->parent = xmalloc(20));
        x->out = data_hash(data_line(o->json));
        memmove(x->sent + 1, x->sent, sizeof x->sent - sizeof *x->sent);
        x->sent[0] = x->out;
        keep(KEEP_RULES);
        send_op(o);
        free(now);
    }
}
static void account_changed(int account) { // 0: all
    for (int i = 0; i < m.accounts.n; i++) {
        if (account && m.accounts.v[i]->id != account) continue;
        Extra *x = extra_of(m.accounts.v[i]->id);
        x->stamp = MAX(x->stamp + 1, clock_now());
        x->send = true, x->again = 0;
    }
    keep(KEEP_RULES);
    if (!sieve_timer) sieve_timer = loop_timer(0.5, sieve_send, NULL);
}
void rules_changed(void) { if (m.ready && !adopting) account_changed(0); }
void rules_box(int box) { // the script names mailboxes by their path: so also when the one it lies in is called otherwise
    for (int i = 0; i < rules.n; i++)
        for (int k = 0; k < rules.v[i]->r.thens.n; k++) {
            int at = rules.v[i]->r.thens.v[k].box;
            for (int up = 0; at && at != box && up < 32; up++) at = box_get(at) ? box_get(at)->parent : 0;
            if (at == box) { rules_changed(); return; }
        }
}
void rules_label_is(int from, int into) {
    for (int i = 0; i < rules.n; i++)
        for (int k = 0; k < rules.v[i]->r.thens.n; k++) if (rules.v[i]->r.thens.v[k].action == RA_LABEL && rules.v[i]->r.thens.v[k].label == from) rules.v[i]->r.thens.v[k].label = into, rules_changed();
}
void rules_label(int label) {
    for (int i = 0; i < rules.n; i++)
        for (int k = 0; k < rules.v[i]->r.thens.n; k++) if (rules.v[i]->r.thens.v[k].action == RA_LABEL && rules.v[i]->r.thens.v[k].label == label) { rules_changed(); return; }
}
static int script_of; // the account whose script is written: only there its ids mean something
static const char *box_there(int id) { const Mailbox *b = box_get(id); return b && b->account == script_of && *b->jid != '#' ? b->jid : NULL; }
static const char *label_keyword(int id) { Label *l = label_get(id); return l ? l->keyword : NULL; }
void rule_sieve(int account, Buf *out) {
    Vec(const Rule *) on = {0};
    // Blocked senders first: nothing else should happen to their mail
    Rule block = {.name = (char *)"Blocked senders", .account = account, .on = true, .any = true};
    for (int i = 0; i < blocked_count(); i++) {
        const char *a = blocked_at(i);
        vec_push(&block.ifs, ((RuleIf){.field = RF_FROM, .op = *a == '@' ? RO_ENDS : RO_IS, .value = (char *)a}));
    }
    if (block.ifs.n) { vec_push(&block.thens, ((RuleThen){.action = RA_JUNK})); vec_push(&block.thens, ((RuleThen){.action = RA_STOP})); vec_push(&on, &block); }
    for (int i = 0; i < rules.n; i++) if (rules.v[i]->r.on && (!rules.v[i]->r.account || rules.v[i]->r.account == account)) vec_push(&on, &rules.v[i]->r);
    // Spam and trash by the names they have in this account
    Vec(Rule *) copies = {0};
    for (int i = 0; i < on.n; i++) {
        Rule *r = xmalloc(sizeof *r);
        rule_copy(r, on.v[i]);
        for (int k = 0; k < r->thens.n; k++) {
            RuleThen *t = &r->thens.v[k];
            Role role = t->action == RA_JUNK ? ROLE_JUNK : t->action == RA_TRASH ? ROLE_TRASH : ROLE_NONE;
            Mailbox *b = role != ROLE_NONE ? box_role(account, role) : NULL;
            if (role != ROLE_NONE) t->box = b && box_ready(b) ? b->id : 0;
            if (t->there && !still_to_come(t)) free(t->there), t->there = NULL;
        }
        vec_push(&copies, r);
        on.v[i] = r;
    }
    const Account *a_ = account_of(account);
    script_of = account;
    sieve_write(on.v, on.n, box_path, a_ && a_->sieve_ids ? box_there : NULL, label_keyword, out);
    const int blocks = block.ifs.n;
    for (int i = 0; i < copies.n; i++) { rule_clear(copies.v[i]); free(copies.v[i]); }
    vec_free(&copies);
    vec_free(&on); vec_free(&block.ifs); vec_free(&block.thens);
    // The answer while away comes before all rules, as one of them may say "stop", but whoever is blocked does not hear of it
    const Extra *x = extra_of(account);
    if (!x->own || !x->away.on || !*x->away.text) return;
    Names need = {0};
    Buf whole = {0};
    const char *body = after_require(out->p ? out->p : "", &need);
    Buf away = {0};
    away_write(&x->away, account, &away, &need);
    for (int i = 0; i < need.n; i++) { buf_str(&whole, i ? ", " : "require ["); sieve_string(&whole, need.v[i]); }
    const char *rest = blocks ? strstr(body, "\n}\n") : NULL; // the end of the first rule: nothing in it has a line of its own that is only a brace
    rest = rest ? rest + 3 : body;
    buf_fmt(&whole, "];\n%.*s\n# Away\n%s%s", (int)(rest - body), body, away.p, rest);
    buf_free(&away); buf_free(out); names_free(&need);
    *out = whole;
}

// ── Editing ─────────────────────────────────────────────────────
int rule_count(void) { return rules.n; }
Rule *rule_at(int i) { return i >= 0 && i < rules.n ? &rules.v[i]->r : NULL; }
int rule_save(const Rule *r) {
    Placed *old = rule_get(r->id), p = {.r = *r, .at = old ? old->at : rules.n ? rules.v[rules.n - 1]->at + 1 : 1};
    u64 k;
    random_bytes(&k, sizeof k);
    if (old) memcpy(p.key, old->key, sizeof p.key); else snprintf(p.key, sizeof p.key, "k%016llx", (unsigned long long)k);
    int id = old ? r->id : ++rule_last;
    act_begin();
    change(K_RULE, id, &p);
    act_end(old ? tr("Changed the rule %s") : tr("Added the rule %s"), rule_get(id)->r.name);
    return id;
}
void rule_delete(int id) {
    Placed *p = rule_get(id);
    if (!p) return;
    char *name = xstrdup(p->r.name);
    act_begin();
    change(K_RULE, id, NULL);
    act_end(tr("Deleted the rule %s"), name);
    free(name);
}
void rule_move(int id, int to) {
    Placed *p = rule_get(id);
    if (!p) return;
    int at = 0;
    while (rules.v[at] != p) at++;
    to = CLAMP(to, 0, rules.n - 1);
    if (at == to) return;
    int after = to > at ? to : to - 1; // the one it will follow
    double low = after >= 0 ? rules.v[after]->at : rules.v[0]->at - 2, high = after + 1 < rules.n ? rules.v[after + 1]->at : low + 2;
    Placed t = *p;
    t.at = (low + high) / 2;
    char *name = xstrdup(p->r.name);
    act_begin();
    change(K_RULE, id, &t);
    act_end(tr("Moved the rule %s"), name);
    free(name);
}
// A rule stays within an account, as it does on the server for letters that arrive: into ana's box go ana's. Archive, trash and spam every account has for itself
static void goes_or_copied(const Ints *hit, int box, bool copy) {
    const Mailbox *b = box_get(box);
    if (!b) return;
    if (!copy && b->role == ROLE_ARCHIVE) { act_archive_from(hit->v, hit->n, SMART_ALL_INBOXES); return; }
    const bool all = !copy && (b->role == ROLE_TRASH || b->role == ROLE_JUNK);
    Ints own = {0};
    for (int i = 0; i < hit->n; i++) if (all || m.em[hit->v[i]]->account == b->account) vec_push(&own, hit->v[i]);
    if (copy) act_copy(own.v, own.n, box); else act_move_from(own.v, own.n, box, SMART_ALL_INBOXES); // out of the inbox, not out of where it was copied to
    vec_free(&own);
}
int rule_run(int id) {
    Placed *p = rule_get(id);
    if (!p) return 0;
    const Rule *r = &p->r;
    Ints hit = {0};
    for (int i = 1; i < m.n_em; i++)
        if (email_live(i) && email_in_role(m.em[i], ROLE_INBOX) && (!r->account || m.em[i]->account == r->account) && rule_matches(r, m.em[i])) vec_push(&hit, i);
    char c[96];
    snprintf(c, sizeof c, "%s", count_text(hit.v, hit.n));
    act_begin();
    for (int i = 0; i < r->thens.n; i++) {
        const RuleThen *t = &r->thens.v[i];
        switch (t->action) { // forwarding and refusing are for mail that arrives
        case RA_MOVE: case RA_COPY: goes_or_copied(&hit, t->box, t->action == RA_COPY); break;
        case RA_LABEL: act_label(hit.v, hit.n, t->label, true); break;
        case RA_READ: act_flag(hit.v, hit.n, F_SEEN, true); break;
        case RA_STAR: act_flag(hit.v, hit.n, F_STAR, true); break;
        case RA_TRASH: act_delete(hit.v, hit.n, SMART_ALL_INBOXES); break; // each into the trash of its own account
        case RA_JUNK: act_junk(hit.v, hit.n, true); break;
        case RA_FORWARD: case RA_REJECT: case RA_STOP: break;
        }
        if (t->action == RA_STOP) break;
    }
    act_end(tr("Ran the rule %s on %s"), r->name, c);
    int n = hit.n;
    vec_free(&hit);
    return n;
}

// ── On disk: mailboxes by their server names ────────────────────
static void rule_json(JW *w, const Placed *p, bool script) { // script: without our own numbers, which mean nothing to another computer. So all of them write the same
    const Rule *r = &p->r;
    jw_obj(w);
    jw_kstr(w, "key", p->key); jw_kint(w, "stamp", p->stamp);
    if (!script) jw_kint(w, "id", r->id);
    jw_kint(w, "account", script ? r->account != 0 : r->account); jw_kstr(w, "name", r->name); jw_kbool(w, "on", r->on); jw_kbool(w, "any", r->any);
    jw_key(w, "ifs");
    jw_arr(w);
    for (int k = 0; k < r->ifs.n; k++) {
        const RuleIf *f = &r->ifs.v[k];
        jw_obj(w);
        jw_kint(w, "field", f->field); jw_kint(w, "op", f->op);
        if (f->value) jw_kstr(w, "value", f->value);
        if (f->header) jw_kstr(w, "header", f->header);
        jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_key(w, "thens");
    jw_arr(w);
    for (int k = 0; k < r->thens.n; k++) {
        const RuleThen *t = &r->thens.v[k];
        Mailbox *b = box_get(t->box);
        Label *l = label_get(t->label);
        jw_obj(w);
        jw_kint(w, "do", t->action); if (!script) jw_kint(w, "label", t->label);
        if (l) { jw_kstr(w, "keyword", l->keyword); jw_kstr(w, "labelName", l->name); jw_kint(w, "color", l->color); }
        if (b) { jw_kstr(w, "box", b->jid); if (!script) jw_kint(w, "boxAccount", b->account); jw_kstr(w, "boxPath", box_path(b->id)); }
        if (still_to_come(t)) {
            jw_kstr(w, "box", t->there_id);
            if (!script) jw_kint(w, "boxAccount", t->there_in), jw_kint(w, "awaited", t->there_at);
            jw_kstr(w, "boxPath", t->there);
        }
        if (t->value) jw_kstr(w, "value", t->value);
        jw_end_obj(w);
    }
    jw_end_arr(w);
    jw_end_obj(w);
}
// home: the account of the script it came in, where our numbers mean nothing; 0: from our own disk
static Placed *rule_read(const Json *b, int id, int home) {
    Placed *p = xcalloc(1, sizeof *p);
    p->at = rules.n ? rules.v[rules.n - 1]->at + 1 : 1;
    p->stamp = json_int(b, "stamp", 0);
    if (json_str(b, "key") && *json_str(b, "key")) snprintf(p->key, sizeof p->key, "%s", json_str(b, "key")); else {
        bool taken = true;
        for (int nth = 0; taken; nth++) {
            old_key(p->key, json_str(b, "name"), nth);
            taken = false;
            for (int i = 0; i < rules.n; i++) taken |= str_eq(rules.v[i]->key, p->key);
        }
    }
    int account = (int)json_int(b, "account", 0);
    p->r = (Rule){.id = id, .account = home && account ? home : account, .name = xstrdup(json_str(b, "name")), .on = json_bool(b, "on", true), .any = json_bool(b, "any", false)};
    for (const Json *f = json_get(b, "ifs") ? json_get(b, "ifs")->child : NULL; f; f = f->next)
        vec_push(&p->r.ifs, ((RuleIf){(RuleField)CLAMP(json_int(f, "field", 0), 0, RF_HEADER), (RuleOp)CLAMP(json_int(f, "op", 0), 0, RO_EXISTS),
                                      dup_or(json_str(f, "value")), dup_or(json_str(f, "header"))}));
    for (const Json *t = json_get(b, "thens") ? json_get(b, "thens")->child : NULL; t; t = t->next) {
        // Rules are read before the mailboxes; model_box finds or makes the entry that the engine will fill
        const char *box = json_str(t, "box"), *kw = json_str(t, "keyword");
        int label = label_renumbered((int)json_int(t, "label", 0)), in = home ? home : (int)json_int(t, "boxAccount", 0), id_ = 0;
        const i64 since = home ? clock_now() : json_int(t, "awaited", 0);
        if (box && *box != '#') id_ = since ? model_box_id(in, box) : model_box(in, box)->id;
        if (home && kw) label = label_for_keyword(kw, json_str(t, "labelName"), (u32)json_int(t, "color", 0));
        vec_push(&p->r.thens, ((RuleThen){(RuleDo)CLAMP(json_int(t, "do", 0), 0, RA_REJECT), id_, label, dup_or(json_str(t, "value"))}));
        const char *path = json_str(t, "boxPath");
        RuleThen *then = &p->r.thens.v[p->r.thens.n - 1];
        if (since && box && *box != '#' && !id_ && path && *path) then->there = str_line(xstrdup(path)), then->there_id = xstrdup(box), then->there_in = in, then->there_at = since;
    }
    return p;
}
void rules_save(JW *w) {
    jw_kint(w, "next", rule_last);
    jw_key(w, "rules");
    jw_arr(w);
    for (int i = 0; i < rules.n; i++) rule_json(w, rules.v[i], false);
    jw_end_arr(w);
    jw_key(w, "accounts");
    jw_arr(w);
    for (int i = 0; i < extras.n; i++) {
        const Extra *x = extras.v[i];
        jw_obj(w);
        jw_kint(w, "account", x->account); jw_kint(w, "stamp", x->stamp); jw_kbool(w, "waiting", x->waiting || x->send);
        if (x->own) { jw_key(w, "away"); away_json(w, &x->away, x->away_at); }
        if (x->base) jw_kstr(w, "base", x->base);
        char prints[8][20];
        for (int k = 0; k < 8; k++) snprintf(prints[k], sizeof prints[k], "%llx", (unsigned long long)(k ? k > 1 ? x->sent[k - 2] : x->out : x->seen));
        jw_key(w, "scripts"); jw_arr(w);
        for (int k = 0; k < 8; k++) jw_str(w, prints[k]);
        jw_end_arr(w);
        jw_end_obj(w);
    }
    jw_end_arr(w);
}
void rules_load(const Json *j) {
    for (const Json *b = json_get(j, "rules") ? json_get(j, "rules")->child : NULL; b; b = b->next) {
        int id = (int)json_int(b, "id", 0);
        if (id <= 0) continue;
        bool there = false;
        for (int i = 0; i < rules.n; i++) there |= str_eq(rules.v[i]->r.name, json_str(b, "name"));
        if (there && m.ready) continue; // read a second time, see model_kept_again
        if (rule_get(id)) id = MAX(rule_last, (int)json_int(j, "next", 0)) + 1;
        Placed *p = rule_read(b, id, 0);
        vec_push(&rules, p);
        rule_last = MAX(rule_last, id);
    }
    rule_last = MAX(rule_last, (int)json_int(j, "next", 0));
    for (const Json *b = json_get(j, "accounts") ? json_get(j, "accounts")->child : NULL; b; b = b->next) {
        Extra *x = extra_of((int)json_int(b, "account", 0));
        if (json_int(b, "stamp", 0) < x->stamp) continue;
        x->stamp = json_int(b, "stamp", 0);
        x->waiting = json_bool(b, "waiting", false);
        if ((x->own = json_get(b, "away") != NULL)) away_load(json_get(b, "away"), &x->away), x->away_at = json_int(json_get(b, "away"), "stamp", 0);
        free(x->base);
        x->base = dup_or(json_str(b, "base"));
        const Json *print = json_get(b, "scripts") ? json_get(b, "scripts")->child : NULL;
        for (int k = 0; k < 8; k++, print = print ? print->next : NULL) *(k ? k > 1 ? &x->sent[k - 2] : &x->out : &x->seen) = print && print->type == J_STR ? strtoull(print->str, NULL, 16) : 0;
    }
}

// ── News from the server ────────────────────────────────────────
// Two computers, one script. What is here, what the server has now, and what it had when this computer last looked are compared rule by rule: what only one side
// changed is kept, and where both changed the same rule, the newer one. A rule that one side deleted and the other changed stays
typedef struct { const Json *j; const char *name; char key[20]; u64 is; i64 stamp; int mate; } Seen; // is: all that it says, without our numbers. mate: the one here, or -1
typedef Vec(Seen) Seens;
static u64 rule_says(const Json *r) {
    Buf b = {0};
    buf_fmt(&b, "%s\n%d%d%d", json_str(r, "name") ? json_str(r, "name") : "", json_int(r, "account", 0) != 0, json_bool(r, "on", true), json_bool(r, "any", false));
    for (const Json *f = json_get(r, "ifs") ? json_get(r, "ifs")->child : NULL; f; f = f->next)
        buf_fmt(&b, "\nif %d %d %s\t%s", (int)json_int(f, "field", 0), (int)json_int(f, "op", 0), json_str(f, "header") ? json_str(f, "header") : "", json_str(f, "value") ? json_str(f, "value") : "");
    for (const Json *t = json_get(r, "thens") ? json_get(r, "thens")->child : NULL; t; t = t->next)
        buf_fmt(&b, "\nthen %d %s\t%s\t%s", (int)json_int(t, "do", 0), json_str(t, "box") ? json_str(t, "box") : "", json_str(t, "keyword") ? json_str(t, "keyword") : "", json_str(t, "value") ? json_str(t, "value") : "");
    const u64 h = hash_bytes(b.p, b.n, 1);
    buf_free(&b);
    return h;
}
static Seens seen_rules(const Json *data) {
    Seens all = {0};
    for (const Json *r = json_get(data, "rules") ? json_get(data, "rules")->child : NULL; r; r = r->next) {
        Seen s = {.j = r, .name = json_str(r, "name") ? json_str(r, "name") : "", .is = rule_says(r), .stamp = json_int(r, "stamp", 0), .mate = -1};
        if (json_str(r, "key") && *json_str(r, "key")) snprintf(s.key, sizeof s.key, "%s", json_str(r, "key"));
        else {
            int nth = 0;
            for (int i = 0; i < all.n; i++) nth += *all.v[i].key == 'n' && str_eq(all.v[i].name, s.name);
            old_key(s.key, s.name, nth);
        }
        vec_push(&all, s);
    }
    return all;
}
static int seen_as(const Seens *in, const Seen *s) { // by its key. By its name where one of them comes from a version without keys, or both say the same
    for (int i = 0; i < in->n; i++) if (in->v[i].mate < 0 && str_eq(in->v[i].key, s->key)) return i;
    for (int i = 0; i < in->n; i++) if (in->v[i].mate < 0 && str_eq(in->v[i].name, s->name) && (in->v[i].is == s->is || *in->v[i].key == 'n' || *s->key == 'n')) return i;
    return -1;
}
static bool in_order_of(const Seens *a, const Seens *b) { // those that are in both come in the same order
    int last = -1;
    for (int i = 0; i < a->n; i++)
        for (int k = 0; k < b->n; k++) if (str_eq(a->v[i].key, b->v[k].key)) { if (k < last) return false; last = k; break; }
    return true;
}
static int rule_at_key(const char *key, int account) { for (int i = 0; i < rules.n; i++) if (of_account(&rules.v[i]->r, account) && str_eq(rules.v[i]->key, key)) return i; return -1; }
static void rule_out(int i) { after_frame(kr_free, rules.v[i]); vec_del(&rules, i); }
static void rule_after(Placed *p, int before) { // before: where the one lies that it follows; -1: it is the first
    const double low = before >= 0 ? rules.v[before]->at : rules.n ? rules.v[0]->at - 2 : 0, high = before + 1 < rules.n ? rules.v[before + 1]->at : low + 2;
    p->at = (low + high) / 2;
    insert(p);
}
static void order_of(const Seens *theirs, int account) { // the other side has moved them, and nobody here did
    Vec(Placed *) all = {0};
    for (int i = 0; i < rules.n; i++) if (of_account(&rules.v[i]->r, account)) vec_push(&all, rules.v[i]);
    double *at = xmalloc((size_t)MAX(all.n, 1) * sizeof *at);
    for (int i = 0; i < all.n; i++) at[i] = all.v[i]->at;
    int k = 0;
    typeof(all) now = {0};
    for (int t = -1; t < theirs->n; t++) { // each with those behind it that only this side has
        int i = 0;
        while (t >= 0 && i < all.n && !str_eq(all.v[i]->key, theirs->v[t].key)) i++;
        if (i >= all.n) continue;
        if (t >= 0) vec_push(&now, all.v[i]), i++;
        for (; i < all.n; i++) {
            bool both = false;
            for (int o = 0; o < theirs->n; o++) both |= str_eq(theirs->v[o].key, all.v[i]->key);
            if (both) break;
            vec_push(&now, all.v[i]);
        }
    }
    for (int i = 0; i < now.n; i++) now.v[i]->at = at[k++];
    for (int i = 0; i < now.n; i++) for (int o = 0; o < rules.n; o++) if (rules.v[o] == now.v[i]) { vec_del(&rules, o); insert(now.v[i]); break; }
    free(at);
    vec_free(&all); vec_free(&now);
}
static bool rules_merge(int account, const Json *mine, const Json *theirs, const Json *base) { // true: something is here that the server has not
    Seens M = seen_rules(mine), T = seen_rules(theirs), B = seen_rules(base);
    bool differs = false;
    const bool moved = !in_order_of(&T, &B) && in_order_of(&M, &B);
    for (int i = 0; i < M.n; i++) {
        const int t = seen_as(&T, &M.v[i]), b = seen_as(&B, &M.v[i]), at = rule_at_key(M.v[i].key, account);
        if (at < 0) continue;
        if (b >= 0) B.v[b].mate = i;
        if (t < 0) {
            if (b >= 0 && B.v[b].is == M.v[i].is) rule_out(at); else differs = true;
            continue;
        }
        Seen *s = &T.v[t];
        Placed *p = rules.v[at];
        s->mate = i;
        if (strcmp(s->key, p->key) < 0) snprintf(p->key, sizeof p->key, "%s", s->key); else snprintf(s->key, sizeof s->key, "%s", p->key); // both computers settle on the same one
        if (s->is == M.v[i].is) { p->stamp = s->stamp; continue; } // said twice, once is enough
        const bool here = b < 0 || B.v[b].is != M.v[i].is, there = b < 0 || B.v[b].is != s->is;
        if (!there || (here && s->stamp <= p->stamp)) { differs = true; continue; }
        Placed *n = rule_read(s->j, p->r.id, account);
        n->at = p->at;
        snprintf(n->key, sizeof n->key, "%s", s->key);
        rules.v[at] = n;
        after_frame(kr_free, p);
    }
    for (int t = 0, before = -1; t < T.n; t++) {
        const int at = rule_at_key(T.v[t].key, account);
        if (T.v[t].mate >= 0) { before = at; continue; }
        const int b = seen_as(&B, &T.v[t]);
        if ((b >= 0 && B.v[b].is == T.v[t].is) || rules.n >= 500) { differs = true; continue; } // deleted here
        Placed *n = rule_read(T.v[t].j, ++rule_last, account);
        memcpy(n->key, T.v[t].key, sizeof n->key);
        rule_after(n, before);
        before = rule_at_key(n->key, account);
    }
    if (moved) order_of(&T, account);
    Seens now = {0};
    for (int i = 0; i < rules.n; i++) if (of_account(&rules.v[i]->r, account)) { Seen s = {0}; memcpy(s.key, rules.v[i]->key, sizeof s.key); vec_push(&now, s); }
    differs |= !in_order_of(&now, &T);
    vec_free(&M); vec_free(&T); vec_free(&B); vec_free(&now);
    return differs;
}
static bool lists(const Json *data, const char *address) {
    for (const Json *b = json_get(data, "blocked") ? json_get(data, "blocked")->child : NULL; b; b = b->next) if (b->type == J_STR && str_ieq(b->str, address)) return true;
    return false;
}
static bool blocked_merge(const Json *theirs, const Json *base) {
    bool differs = false, news = false;
    JW w = {0};
    jw_obj(&w); jw_key(&w, "blocked"); jw_arr(&w);
    for (int i = 0; i < blocked_count(); i++) {
        const bool there = lists(theirs, blocked_at(i));
        if (!there && lists(base, blocked_at(i))) { news = true; continue; }
        differs |= !there;
        jw_str(&w, blocked_at(i));
    }
    for (const Json *b = json_get(theirs, "blocked") ? json_get(theirs, "blocked")->child : NULL; b; b = b->next) {
        bool here = false;
        for (int i = 0; b->type == J_STR && i < blocked_count(); i++) here |= str_ieq(blocked_at(i), b->str);
        if (here || b->type != J_STR) continue;
        if (lists(base, b->str)) differs = true; else news = true, jw_str(&w, b->str);
    }
    jw_end_arr(&w); jw_end_obj(&w);
    Arena arena = {0};
    if (news) blocked_replace(json_parse(&arena, w.b.p, w.b.n)), keep(KEEP_BLOCKED);
    arena_free(&arena);
    buf_free(&w.b);
    return differs;
}
static u64 away_says(const Json *data) {
    const Json *a = json_get(data, "away");
    Buf b = {0};
    if (a) buf_fmt(&b, "%d %lld %lld %s\n%s", json_bool(a, "on", false), (long long)json_int(a, "from", 0), (long long)json_int(a, "to", 0), json_str(a, "subject") ? json_str(a, "subject") : "", json_str(a, "text") ? json_str(a, "text") : "");
    const u64 h = a ? hash_bytes(b.p, b.n, 1) : 0;
    buf_free(&b);
    return h;
}
static bool away_merge(Extra *x, const Json *mine, const Json *theirs, const Json *base) {
    const u64 is = away_says(mine), there = away_says(theirs), was = away_says(base);
    const Json *a = json_get(theirs, "away");
    if (is == there) return false;
    if (there == was || (is != was && json_int(a, "stamp", 0) <= x->away_at)) return true;
    if ((x->own = a != NULL)) away_load(a, &x->away), x->away_at = json_int(a, "stamp", 0); else away_clear(&x->away);
    return false;
}
static u64 for_all(void) { // what stands in the scripts of all accounts
    JW w = {0};
    jw_obj(&w); jw_key(&w, "rules"); jw_arr(&w);
    for (int i = 0; i < rules.n; i++) if (!rules.v[i]->r.account) rule_json(&w, rules.v[i], true);
    jw_end_arr(&w);
    blocked_save(&w);
    jw_end_obj(&w);
    const u64 h = hash_bytes(w.b.p, w.b.n, 1);
    buf_free(&w.b);
    return h;
}
static bool script_merge(Extra *x, const char *data) {
    Arena arena = {0};
    const Json *theirs = json_parse(&arena, data, strcspn(data, "\r\n"));
    if (!theirs || theirs->type != J_OBJ) { arena_free(&arena); return false; } // cut off, or changed by hand
    char *is = data_now(x);
    const Json *mine = json_parse(&arena, is, strlen(is)), *base = x->base ? json_parse(&arena, x->base, strlen(x->base)) : NULL;
    // Without a base: something was changed here before we knew that there was a script, and both count; or a version that kept none has left only the time
    const i64 stamp = json_int(theirs, "stamp", 0);
    if (!base && x->stamp && !x->waiting) base = stamp > x->stamp ? mine : theirs;
    const u64 was = for_all();
    adopting = true;
    bool differs = rules_merge(x->account, mine, theirs, base);
    differs |= blocked_merge(theirs, base);
    differs |= away_merge(x, mine, theirs, base);
    adopting = false;
    for (int i = 0; was != for_all() && i < extras.n; i++) {
        const Account *a = account_of(extras.v[i]->account);
        if (extras.v[i] == x || !a || !a->can_sieve) continue;
        extras.v[i]->send = true, extras.v[i]->stamp = MAX(extras.v[i]->stamp + 1, clock_now());
        if (!sieve_timer) sieve_timer = loop_timer(0.5, sieve_send, NULL);
    }
    x->stamp = MAX(x->stamp, stamp);
    if (differs) x->stamp = MAX(x->stamp + 1, clock_now()); // a version that goes by the time takes it too
    free(is);
    arena_free(&arena);
    vacations_forget();
    keep(KEEP_BLOCKED);
    return differs;
}
static bool any_here(const Extra *x) { for (int i = 0; i < rules.n; i++) if (of_account(&rules.v[i]->r, x->account)) return true; return blocked_count() || (x->own && x->away.on); }
static void script_print(const char *script, char out[20]) { snprintf(out, 20, "%016llx", (unsigned long long)hash_str(script)); }
static const char NEVER[] = "{}"; // Extra.base
static bool script_news(Extra *x, const char *now) { // the server's script as it is. True: ours has to go up
    const u64 print = hash_str(now);
    const char *data = data_line(now);
    // Nothing of ours has ever stood there: that is known, too. Else the first rule of the other computer would count as one that was deleted here, or ours as deleted there (1032)
    if (!data && !x->base) x->base = xstrdup(NEVER), keep(KEEP_RULES);
    if (print == x->seen) return x->waiting || x->send;
    const u64 is = data_hash(data);
    bool go = x->waiting || x->send, own = false;
    for (int i = 0; i < COUNT(x->sent); i++) own |= x->sent[i] == is;
    x->seen = print;
    if (is == x->out) x->out = 0;
    else {
        if (data && !(own && x->out)) go |= script_merge(x, data); // one of ours while a later one is under way is no news
        go |= x->out != 0; // an order that was built from another script is not carried out
        go |= !data && x->base && !str_eq(x->base, NEVER) && any_here(x); // another program has put its own in the place of ours: it stays, and ours goes in once more, or the rules in the window would be none
    }
    if (data) { free(x->base); x->base = xstrndup(data, strcspn(data, "\r\n")); }
    keep(KEEP_RULES);
    touch(CH_SETTINGS);
    if (!go || x->waiting || x->send) return go;
    if (llabs(clock_now() - x->again_at) > 3600) x->again = 0, x->again_at = clock_now();
    return x->again++ < 4; // two programs that take each other's away do not go on for ever
}
void rules_news(void) { // the engine has the script, or the server's vacation answer, as they are now
    vacations_forget();
    if (m.demo || adopting) return;
    bool send = false;
    for (int i = 0; i < m.accounts.n; i++) {
        Extra *x = extra_of(m.accounts.v[i]->id);
        char *now = server_blob("sieve", x->account);
        if (now && script_news(x, now)) x->send = send = true;
        free(now);
    }
    if (send && !sieve_timer) sieve_timer = loop_timer(0.5, sieve_send, NULL);
}

// ── Vacation ────────────────────────────────────────────────────
typedef struct { int account; Vacation v; } Away; // as shown
static Vec(Away *) aways;
Vacation *vacation_get(int account) {
    if (!account_of(account)) return NULL;
    for (int i = 0; i < aways.n; i++) if (aways.v[i]->account == account) return &aways.v[i]->v;
    Away *a = xcalloc(1, sizeof *a);
    a->account = account;
    const Extra *x = extra_of(account);
    char *s = server_blob("vacation", account);
    if (s) vacation_from_json(s, &a->v);
    free(s);
    if (x->own && !a->v.on) away_copy(&a->v, &x->away); // one that was switched on elsewhere is the one in force
    if (!a->v.subject) a->v.subject = xstrdup("");
    if (!a->v.text) a->v.text = xstrdup("");
    vec_push(&aways, a);
    return &a->v;
}
void vacations_forget(void) {
    for (int i = 0; i < aways.n; i++) { away_clear(&aways.v[i]->v); after_frame(free, aways.v[i]); }
    vec_free(&aways);
}
void vacation_set(int account, const Vacation *v) {
    Vacation *mine = vacation_get(account);
    if (!mine) return;
    away_copy(mine, v);
    Extra *x = extra_of(account);
    if (account_of(account)->can_sieve) {
        x->own = true, x->away_at = clock_now();
        away_copy(&x->away, mine);
        server_away_off(account); // this one is in force now
        account_changed(account);
    } else {
        Op *o = op_new(OP_VACATION, account);
        o->json = vacation_to_json(mine);
        char key[40];
        snprintf(key, sizeof key, "vacation-%d", account);
        if (!m.demo) engine_save_blob(key, o->json);
        send_op(o);
    }
    touch(CH_SETTINGS);
}
void rules_account_gone(int id) {
    for (int i = rules.n; i-- > 0;) if (rules.v[i]->r.account == id) rule_out(i);
    for (int i = extras.n; i-- > 0;) {
        if (extras.v[i]->account != id) continue;
        away_clear(&extras.v[i]->away);
        free(extras.v[i]->base); free(extras.v[i]);
        vec_del(&extras, i);
    }
    vacations_forget();
    keep(KEEP_RULES);
}
void rules_reset(void) {
    if (sieve_timer) { loop_cancel(sieve_timer); sieve_timer = 0; }
    for (int i = 0; i < rules.n; i++) after_frame(kr_free, rules.v[i]);
    vec_free(&rules);
    rule_last = 0;
    vacations_forget();
    for (int i = 0; i < extras.n; i++) { away_clear(&extras.v[i]->away); free(extras.v[i]->base); free(extras.v[i]); }
    vec_free(&extras);
}
void rules_flush(void) { if (sieve_timer) { loop_cancel(sieve_timer); sieve_send(NULL); } }
