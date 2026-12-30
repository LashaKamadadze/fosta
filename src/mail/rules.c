// Rules: kept here in order, given to the server as one Sieve script, and run
// here when asked to. The vacation answer, too.
#include "mail/model.h"
#include "mail/jmap_map.h"
#include "pim/pim.h"
#include <strings.h>
#include <time.h>

typedef struct { Rule r; double at; } Placed; // `at` orders them; Rule comes first, so that a Placed is a Rule
static Vec(Placed *) rules;
static int rule_last;

static Placed *rule_get(int id) { for (int i = 0; i < rules.n; i++) if (rules.v[i]->r.id == id) return rules.v[i]; return NULL; }
static void *kr_get(int id) { return rule_get(id); }
static char *dup_or(const char *s) { return s ? xstrdup(s) : NULL; }
static void rule_copy(Rule *to, const Rule *r) {
    *to = (Rule){.id = r->id, .account = r->account, .name = xstrdup(r->name), .on = r->on, .any = r->any};
    for (int i = 0; i < r->ifs.n; i++) { RuleIf f = r->ifs.v[i]; f.value = dup_or(f.value); f.header = dup_or(f.header); vec_push(&to->ifs, f); }
    for (int i = 0; i < r->thens.n; i++) { RuleThen t = r->thens.v[i]; t.value = dup_or(t.value); vec_push(&to->thens, t); }
}
static void *kr_copy(const void *p) {
    const Placed *o = p;
    Placed *n = xmalloc(sizeof *n);
    n->at = o->at;
    rule_copy(&n->r, &o->r);
    return n;
}
static void rule_clear(Rule *r) {
    for (int i = 0; i < r->ifs.n; i++) { free(r->ifs.v[i].value); free(r->ifs.v[i].header); }
    for (int i = 0; i < r->thens.n; i++) free(r->thens.v[i].value);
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
static void kr_put(int id, const void *from, const void *to) {
    (void)from;
    for (int i = 0; i < rules.n; i++) if (rules.v[i]->r.id == id) { after_frame(kr_free, rules.v[i]); vec_del(&rules, i); break; }
    if (to) { Placed *n = kr_copy(to); n->r.id = id; insert(n); }
    rules_changed();
    touch(CH_SETTINGS);
}
const KindInfo kind_rule = {kr_get, kr_copy, kr_free, kr_put};

// ── What an account has beside its rules ────────────────────────
// stamp: when rules, blocked senders or the vacation answer were last changed, by
// whichever device. away: the answer goes into the script with the rules, because a
// server runs one script at a time: its own VacationResponse would switch the rules off
typedef struct { int account; i64 stamp; bool own; Vacation away; bool waiting; } Extra;
static Vec(Extra *) extras;
static bool adopting;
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
// `require` has to come before everything else in a script: collects what it names, returns what comes after
static const char *after_require(const char *s, Names *need) {
    const char *rest = s;
    for (;;) {
        s += strspn(s, " \t\r\n");
        if (*s == '#') { s += strcspn(s, "\n"); continue; }
        if (!strncmp(s, "/*", 2)) { const char *e = strstr(s + 2, "*/"); if (!e) return rest; s = e + 2; continue; }
        if (strncasecmp(s, "require", 7) || !strchr(" \t\r\n[\"", s[7])) return rest;
        for (s += 7; *s && *s != ';';) {
            if (*s != '"') { s++; continue; }
            const char *e = strchr(s + 1, '"');
            if (!e) return rest;
            name_add(need, s + 1, (size_t)(e - s - 1));
            s = e + 1;
        }
        if (*s) s++;
        rest = s;
    }
}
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
static void rule_json(JW *w, const Rule *r);
static void away_json(JW *w, const Vacation *v) {
    jw_obj(w);
    jw_kbool(w, "on", v->on); jw_kint(w, "from", v->from); jw_kint(w, "to", v->to); jw_kstr(w, "subject", v->subject ? v->subject : ""); jw_kstr(w, "text", v->text ? v->text : "");
    jw_end_obj(w);
}
static void away_load(const Json *j, Vacation *v) {
    away_clear(v);
    *v = (Vacation){json_bool(j, "on", false), json_int(j, "from", 0), json_int(j, "to", 0), xstrdup(json_str(j, "subject")), xstrdup(json_str(j, "text"))};
}
// The whole of it, as the server gets it: with everything in a comment as well, for
// our other devices and for a new start
static void script_whole(int account, const char *now, Buf *out) {
    Extra *x = extra_of(account);
    Names need = {0};
    Buf ours = {0};
    rule_sieve(account, &ours);
    const char *body = after_require(ours.p ? ours.p : "", &need), *old = NULL;
    // What somebody else wrote goes on working after ours
    if (now && data_line(now)) { old = strstr(now, BEFORE); old = old ? old + strlen(BEFORE) : NULL; }
    else if (now && !server_away(account, NULL)) old = now;
    const char *rest = old ? after_require(old, &need) : NULL;
    if (rest && !rest[strspn(rest, " \t\r\n")]) rest = NULL;
    if (x->stamp || rest) {
        for (int i = 0; i < need.n; i++) { buf_str(out, i ? ", " : "require ["); sieve_string(out, need.v[i]); }
        if (need.n) buf_str(out, "];\n");
        JW w = {0};
        jw_obj(&w);
        jw_kint(&w, "stamp", x->stamp);
        jw_key(&w, "rules"); jw_arr(&w);
        for (int i = 0; i < rules.n; i++) if (!rules.v[i]->r.account || rules.v[i]->r.account == account) rule_json(&w, &rules.v[i]->r);
        jw_end_arr(&w);
        blocked_save(&w);
        if (x->own) { jw_key(&w, "away"); away_json(&w, &x->away); }
        jw_end_obj(&w);
        buf_fmt(out, "%s%s\n", DATA, w.b.p);
        buf_free(&w.b);
        buf_str(out, body);
        if (rest) buf_fmt(out, "\n%s%s", BEFORE, rest);
    }
    names_free(&need);
    buf_free(&ours);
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
static void sieve_send(void *user) {
    (void)user;
    sieve_timer = 0;
    for (int i = 0; i < m.accounts.n; i++) {
        Account *a = m.accounts.v[i];
        if (!a->can_sieve) continue;
        Extra *x = extra_of(a->id);
        char *now = server_blob("sieve", a->id);
        x->waiting = !now && !m.demo; // there may be a script that we must not lose: once we have seen it
        if (x->waiting) continue;
        if (server_away(a->id, &x->away)) { x->own = true; server_away_off(a->id); } // switched on elsewhere: it moves in with the rules
        Buf b = {0};
        script_whole(a->id, now, &b);
        Op *o = op_new(OP_SIEVE, a->id);
        o->name = xstrdup("fosta");
        o->json = b.p ? b.p : xstrdup("");
        send_op(o);
        free(now);
    }
}
static void account_changed(int account) { // 0: all
    for (int i = 0; i < m.accounts.n; i++) if (!account || m.accounts.v[i]->id == account) extra_of(m.accounts.v[i]->id)->stamp = MAX(extra_of(m.accounts.v[i]->id)->stamp + 1, clock_now());
    keep(KEEP_RULES);
    if (!sieve_timer) sieve_timer = loop_timer(0.5, sieve_send, NULL);
}
void rules_changed(void) { if (m.ready && !adopting) account_changed(0); }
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
        }
        vec_push(&copies, r);
        on.v[i] = r;
    }
    sieve_write(on.v, on.n, box_path, label_keyword, out);
    for (int i = 0; i < copies.n; i++) { rule_clear(copies.v[i]); free(copies.v[i]); }
    vec_free(&copies);
    vec_free(&on); vec_free(&block.ifs); vec_free(&block.thens);
    // The answer while away comes before all rules, as one of them may say "stop"
    const Extra *x = extra_of(account);
    if (!x->own || !x->away.on || !*x->away.text) return;
    Names need = {0};
    Buf whole = {0};
    const char *body = after_require(out->p ? out->p : "", &need);
    Buf away = {0};
    away_write(&x->away, account, &away, &need);
    for (int i = 0; i < need.n; i++) { buf_str(&whole, i ? ", " : "require ["); sieve_string(&whole, need.v[i]); }
    buf_fmt(&whole, "];\n\n# Away\n%s\n%s", away.p, body);
    buf_free(&away); buf_free(out); names_free(&need);
    *out = whole;
}

// ── Editing ─────────────────────────────────────────────────────
int rule_count(void) { return rules.n; }
Rule *rule_at(int i) { return i >= 0 && i < rules.n ? &rules.v[i]->r : NULL; }
int rule_save(const Rule *r) {
    Placed *old = rule_get(r->id), p = {.r = *r, .at = old ? old->at : rules.n ? rules.v[rules.n - 1]->at + 1 : 1};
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
        case RA_MOVE: act_move_from(hit.v, hit.n, t->box, SMART_ALL_INBOXES); break; // out of the inbox, not out of where it was copied to
        case RA_COPY: act_copy(hit.v, hit.n, t->box); break;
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
static void rule_json(JW *w, const Rule *r) {
    jw_obj(w);
    jw_kint(w, "id", r->id); jw_kint(w, "account", r->account); jw_kstr(w, "name", r->name); jw_kbool(w, "on", r->on); jw_kbool(w, "any", r->any);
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
        jw_kint(w, "do", t->action); jw_kint(w, "label", t->label);
        if (l) { jw_kstr(w, "keyword", l->keyword); jw_kstr(w, "labelName", l->name); jw_kint(w, "color", l->color); }
        if (b) { jw_kstr(w, "box", b->jid); jw_kint(w, "boxAccount", b->account); jw_kstr(w, "boxPath", box_path(b->id)); }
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
    int account = (int)json_int(b, "account", 0);
    p->r = (Rule){.id = id, .account = home && account ? home : account, .name = xstrdup(json_str(b, "name")), .on = json_bool(b, "on", true), .any = json_bool(b, "any", false)};
    for (const Json *f = json_get(b, "ifs") ? json_get(b, "ifs")->child : NULL; f; f = f->next)
        vec_push(&p->r.ifs, ((RuleIf){(RuleField)CLAMP(json_int(f, "field", 0), 0, RF_HEADER), (RuleOp)CLAMP(json_int(f, "op", 0), 0, RO_EXISTS),
                                      dup_or(json_str(f, "value")), dup_or(json_str(f, "header"))}));
    for (const Json *t = json_get(b, "thens") ? json_get(b, "thens")->child : NULL; t; t = t->next) {
        // Rules are read before the mailboxes; model_box finds or makes the entry that the engine will fill
        const char *box = json_str(t, "box"), *kw = json_str(t, "keyword");
        int label = label_renumbered((int)json_int(t, "label", 0)), in = home ? home : (int)json_int(t, "boxAccount", 0), id_ = 0;
        if (box && *box != '#') id_ = home ? model_box_id(in, box) : model_box(in, box)->id;
        if (home && kw) label = label_for_keyword(kw, json_str(t, "labelName"), (u32)json_int(t, "color", 0));
        vec_push(&p->r.thens, ((RuleThen){(RuleDo)CLAMP(json_int(t, "do", 0), 0, RA_REJECT), id_, label, dup_or(json_str(t, "value"))}));
    }
    return p;
}
void rules_save(JW *w) {
    jw_kint(w, "next", rule_last);
    jw_key(w, "rules");
    jw_arr(w);
    for (int i = 0; i < rules.n; i++) rule_json(w, &rules.v[i]->r);
    jw_end_arr(w);
    jw_key(w, "accounts");
    jw_arr(w);
    for (int i = 0; i < extras.n; i++) {
        const Extra *x = extras.v[i];
        jw_obj(w);
        jw_kint(w, "account", x->account); jw_kint(w, "stamp", x->stamp); jw_kbool(w, "waiting", x->waiting || sieve_timer);
        if (x->own) { jw_key(w, "away"); away_json(w, &x->away); }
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
        if ((x->own = json_get(b, "away") != NULL)) away_load(json_get(b, "away"), &x->away);
    }
}

// ── News from the server ────────────────────────────────────────
// Another device of ours has written the script: its rules are ours, if they are newer
// join: something was changed here before we knew that there was a script: both count
static void adopt(Extra *x, const Json *j, bool join) {
    adopting = true;
    x->stamp = MAX(json_int(j, "stamp", 0) + join, x->stamp);
    for (int i = rules.n; !join && i-- > 0;) if (rules.v[i]->r.account == x->account) { after_frame(kr_free, rules.v[i]); vec_del(&rules, i); }
    for (const Json *b = json_get(j, "rules") ? json_get(j, "rules")->child : NULL; b; b = b->next) {
        bool there = false;
        for (int i = 0; i < rules.n; i++) there |= (join || !json_int(b, "account", 0)) && (!rules.v[i]->r.account || rules.v[i]->r.account == x->account) && str_eq(rules.v[i]->r.name, json_str(b, "name"));
        if (there || rules.n >= 500) continue;
        Placed *p = rule_read(b, ++rule_last, x->account); // before the push, which counts first
        vec_push(&rules, p);
    }
    if (join) blocked_load(j); else blocked_replace(j);
    if (!join) x->own = false;
    if (!x->own && (x->own = json_get(j, "away") != NULL)) away_load(json_get(j, "away"), &x->away);
    adopting = false;
    keep(KEEP_RULES); keep(KEEP_BLOCKED);
    vacations_forget();
}
void rules_news(void) { // the engine has the script, or the server's vacation answer, as they are now
    vacations_forget();
    if (m.demo || adopting) return;
    bool send = false;
    for (int i = 0; i < m.accounts.n; i++) {
        Extra *x = extra_of(m.accounts.v[i]->id);
        char *now = server_blob("sieve", x->account);
        const char *data = data_line(now);
        if (data && !sieve_timer) {
            Arena arena = {0};
            const Json *j = json_parse(&arena, data, strcspn(data, "\r\n"));
            if (x->waiting) adopt(x, j, true);
            else if (json_int(j, "stamp", 0) > x->stamp) adopt(x, j, false);
            arena_free(&arena);
        }
        send |= x->waiting && now;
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
        x->own = true;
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
void rules_reset(void) {
    if (sieve_timer) { loop_cancel(sieve_timer); sieve_timer = 0; }
    for (int i = 0; i < rules.n; i++) after_frame(kr_free, rules.v[i]);
    vec_free(&rules);
    rule_last = 0;
    vacations_forget();
    for (int i = 0; i < extras.n; i++) { away_clear(&extras.v[i]->away); free(extras.v[i]); }
    vec_free(&extras);
}
void rules_flush(void) { if (sieve_timer) { loop_cancel(sieve_timer); sieve_send(NULL); } }
