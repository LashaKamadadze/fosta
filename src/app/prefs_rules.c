// Rules: a list read as sentences, ordered by dragging, and an editor that
// shows which letters a rule would have caught while it is being written.
#include "app/prefs.h"
#include "base/loop.h"
#include "pim/pim.h"
#include <math.h>

typedef struct { RuleField field; RuleOp op; Buf value, header; } If;
typedef struct { RuleDo action; int box, label; Buf value; } Then;
static struct {
    bool open;
    int id, account;       // id 0: not saved yet
    Buf name;
    bool on, any;
    Vec(If) ifs;
    Vec(Then) thens;
    bool dirty;
    int timer;
    bool ask_delete, sieve;
    // What it would have caught
    u64 tested;            // of the rule and the mail it was tested on
    int hits, in_inbox;
    int sample[4], samples;
    // The list
    int drag, drag_to;     // rule id, position
    float drag_y;
    int box_then;          // which action waits for a mailbox
} ru;

static const char *text(const Buf *b) { return b->p ? b->p : ""; }
static void set(Buf *b, const char *s) {
    b->n = 0;
    if (b->p) b->p[0] = 0;
    if (s) buf_str(b, s);
}

// ── Sentences ───────────────────────────────────────────────────
static const char *const field_names[] = {
    [RF_FROM] = "the sender", [RF_TO] = "a recipient", [RF_SUBJECT] = "the subject", [RF_BODY] = "the text",
    [RF_LIST] = "the mailing list", [RF_SIZE] = "the size", [RF_ATTACH] = "an attachment", [RF_HEADER] = "the header"};
static const char *box_path(int box) {
    Mailbox *b = box_get(box);
    return b ? box_title(box) : NULL;
}
static void say_if(Buf *b, const RuleIf *c) {
    const char *f = tr(field_names[c->field]), *v = c->value && *c->value ? c->value : "…";
    if (c->field == RF_ATTACH) { buf_str(b, tr("it has an attachment")); return; }
    if (c->field == RF_HEADER) f = arena_printf(&app.ui->frame, "%s %s", f, c->header && *c->header ? c->header : "…");
    if (c->field == RF_SIZE) { // kept in bytes
        char size[32];
        size_text(size, sizeof size, strtoull(v, NULL, 10));
        if (strtoull(v, NULL, 10)) v = size;
        buf_fmt(b, c->op == RO_UNDER ? tr("it is smaller than %s") : tr("it is larger than %s"), v);
        return;
    }
    switch (c->op) {
    case RO_IS: buf_fmt(b, tr("%s is “%s”"), f, v); break;
    case RO_NOT_CONTAINS: buf_fmt(b, tr("%s does not contain “%s”"), f, v); break;
    case RO_STARTS: buf_fmt(b, tr("%s starts with “%s”"), f, v); break;
    case RO_ENDS: buf_fmt(b, tr("%s ends with “%s”"), f, v); break;
    case RO_EXISTS: buf_fmt(b, tr("%s is there"), f); break;
    default: buf_fmt(b, tr("%s contains “%s”"), f, v); break;
    }
}
static void say_then(Buf *b, const RuleThen *a) {
    const char *box = a->box ? box_path(a->box) : NULL;
    Label *l = a->action == RA_LABEL ? label_get(a->label) : NULL;
    switch (a->action) {
    case RA_MOVE: buf_fmt(b, tr("move it to %s"), box ? box : "…"); break;
    case RA_COPY: buf_fmt(b, tr("copy it to %s"), box ? box : "…"); break;
    case RA_LABEL: buf_fmt(b, tr("label it %s"), l ? l->name : "…"); break;
    case RA_READ: buf_str(b, tr("mark it as read")); break;
    case RA_STAR: buf_str(b, tr("star it")); break;
    case RA_TRASH: buf_str(b, tr("delete it")); break;
    case RA_JUNK: buf_str(b, tr("treat it as spam")); break;
    case RA_FORWARD: buf_fmt(b, tr("forward it to %s"), a->value && *a->value ? a->value : "…"); break;
    case RA_REJECT: buf_str(b, tr("send it back")); break;
    case RA_STOP: buf_str(b, tr("skip the rules below")); break;
    }
}
static char *sentence(const Rule *r) {
    Buf b = {0}, ifs = {0}, thens = {0};
    for (int i = 0; i < r->ifs.n; i++) {
        if (i) buf_str(&ifs, r->any ? tr(" or ") : tr(" and "));
        say_if(&ifs, &r->ifs.v[i]);
    }
    for (int i = 0; i < r->thens.n; i++) {
        if (i) buf_str(&thens, i == r->thens.n - 1 ? tr(" and ") : ", ");
        say_then(&thens, &r->thens.v[i]);
    }
    if (r->ifs.n) buf_fmt(&b, tr("If %s, %s."), text(&ifs), thens.n ? text(&thens) : "…");
    else buf_fmt(&b, tr("With every letter: %s."), thens.n ? text(&thens) : "…");
    if (str_ends(b.p, "….")) b.p[--b.n] = 0; // still open: no full stop after it
    char *s = arena_strndup(&app.ui->frame, b.p, b.n);
    buf_free(&b); buf_free(&ifs); buf_free(&thens);
    return s;
}

// ── Between the editor and the model ────────────────────────────
static i64 size_number(const char *s) { // "5 MB", "500k", "1,5 მბ"
    char num[32];
    snprintf(num, sizeof num, "%s", s);
    for (char *c = num; *c; c++) if (*c == ',') *c = '.';
    char *end;
    double v = strtod(num, &end);
    const char *u = s + (end - num);
    while (*u == ' ') u++;
    if (end == num || !(v > 0) || v > 1e12) return 0;
    double by = str_istarts(u, "g") || str_starts(u, "გ") ? 1e9 : str_istarts(u, "k") || str_starts(u, "კ") ? 1e3 : str_istarts(u, "b") || str_starts(u, "ბ") ? 1 : 1e6;
    return (i64)(v * by);
}
static Rule as_rule(void) { // borrows from the editor; free with rule_drop
    Rule r = {.id = ru.id, .account = ru.account, .name = (char *)text(&ru.name), .on = ru.on, .any = ru.any};
    for (int i = 0; i < ru.ifs.n; i++) {
        If *c = &ru.ifs.v[i];
        static char bytes[8][24];
        char *value = (char *)text(&c->value);
        if (c->field == RF_SIZE) {
            value = bytes[i % 8];
            snprintf(value, sizeof bytes[0], "%lld", (long long)size_number(text(&c->value)));
        }
        vec_push(&r.ifs, ((RuleIf){c->field, c->op, value, (char *)text(&c->header)}));
    }
    for (int i = 0; i < ru.thens.n; i++) {
        Then *t = &ru.thens.v[i];
        vec_push(&r.thens, ((RuleThen){t->action, t->box, t->label, (char *)text(&t->value)}));
    }
    return r;
}
static void rule_drop(Rule *r) { vec_free(&r->ifs); vec_free(&r->thens); }
// What is still missing, in words; NULL when the rule can work
static const char *missing(void) {
    for (int i = 0; i < ru.ifs.n; i++) {
        If *c = &ru.ifs.v[i];
        if (c->field == RF_HEADER && !c->header.n) return tr("Name the header to look at.");
        if (c->field == RF_SIZE && !size_number(text(&c->value))) return tr("Write a size, like 5 MB.");
        if (c->field != RF_ATTACH && c->op != RO_EXISTS && !c->value.n) return tr("Fill in what to look for.");
    }
    if (!ru.thens.n) return tr("Choose what should happen.");
    for (int i = 0; i < ru.thens.n; i++) {
        Then *t = &ru.thens.v[i];
        if ((t->action == RA_MOVE || t->action == RA_COPY) && !box_get(t->box)) return tr("Choose a mailbox.");
        if (t->action == RA_LABEL && !label_get(t->label)) return tr("Choose a label.");
        if (t->action == RA_FORWARD && !addr_valid(text(&t->value))) return tr("Write the address to forward to.");
    }
    if (!ru.ifs.n) return tr("Add a condition.");
    return NULL;
}
bool rules_unfinished(void) { return ru.open && ru.dirty && missing(); }
static void write_rule(void) {
    if (ru.timer) loop_cancel(ru.timer);
    ru.timer = 0;
    if (!ru.dirty || !ru.open || missing()) return;
    Rule r = as_rule();
    char *name = NULL;
    if (!ru.name.n) { // a rule without a name is called after what it does
        Buf b = {0};
        say_then(&b, &r.thens.v[0]);
        if (b.n && *b.p >= 'a' && *b.p <= 'z') *b.p -= 32; // the sentence has it in its middle, here it stands alone
        r.name = name = b.p;
    }
    int id = rule_save(&r);
    ru.id = id; // another one, if it had gone meanwhile
    ru.dirty = false;
    free(name);
    rule_drop(&r);
}
static void on_timer(void *user) {
    (void)user;
    ru.timer = 0;
    if (app.ui) write_rule();
}
static void touch(void) {
    ru.dirty = true;
    if (ru.timer) loop_cancel(ru.timer);
    ru.timer = loop_timer(.8, on_timer, NULL);
}
static void editor_close(void) {
    write_rule();
    if (ru.open && ru.dirty && app.ui) // nothing goes away without a word
        ui_toast(app.ui, ru.id ? tr("The rule is not complete, so it stays as it was") : tr("The rule was not complete and is not kept"), NULL, NULL, NULL);
    for (int i = 0; i < ru.ifs.n; i++) buf_free(&ru.ifs.v[i].value), buf_free(&ru.ifs.v[i].header);
    for (int i = 0; i < ru.thens.n; i++) buf_free(&ru.thens.v[i].value);
    vec_free(&ru.ifs);
    vec_free(&ru.thens);
    ru.open = ru.dirty = false;
    ru.id = 0;
    ru.tested = 0;
}
void rules_leave(void) {
    if (ru.open) editor_close();
    ru.sieve = false;
}
static void editor_open(const Rule *r, int account) {
    editor_close();
    ru.open = true;
    ru.id = r ? r->id : 0;
    ru.account = r ? r->account : account;
    set(&ru.name, r ? r->name : "");
    ru.on = r ? r->on : true;
    ru.any = r && r->any;
    if (r) {
        for (int i = 0; i < r->ifs.n; i++) {
            If c = {.field = r->ifs.v[i].field, .op = r->ifs.v[i].op};
            set(&c.value, r->ifs.v[i].value);
            if (c.field == RF_SIZE) {
                char size[32];
                size_text(size, sizeof size, strtoull(text(&c.value), NULL, 10));
                set(&c.value, size);
            }
            set(&c.header, r->ifs.v[i].header);
            vec_push(&ru.ifs, c);
        }
        for (int i = 0; i < r->thens.n; i++) {
            Then t = {.action = r->thens.v[i].action, .box = r->thens.v[i].box, .label = r->thens.v[i].label};
            set(&t.value, r->thens.v[i].value);
            vec_push(&ru.thens, t);
        }
    } else {
        vec_push(&ru.ifs, ((If){.field = RF_FROM, .op = RO_CONTAINS}));
        vec_push(&ru.thens, ((Then){.action = RA_MOVE}));
    }
    *ui_scroll_offset(app.ui, ui_id(app.ui, "prefs-scroll-%d", PAGE_RULES)) = 0;
}
// From a letter: "always do this with mail from ..."
void rule_from_sender(int account, const char *email) {
    settings_open(PAGE_RULES);
    editor_open(NULL, account);
    set(&ru.ifs.v[0].value, email);
}

// ── What it would have caught ───────────────────────────────────
static u64 rule_key(const Rule *r) {
    u64 h = hash_bytes(&(int[]){r->any, r->ifs.n, (int)mail_version()}, 12, 3);
    for (int i = 0; i < r->ifs.n; i++) {
        h = hash_bytes(&(int[]){r->ifs.v[i].field, r->ifs.v[i].op}, 8, h);
        h ^= hash_str(r->ifs.v[i].value) * 3 + hash_str(r->ifs.v[i].header) * 7;
    }
    return h | 1;
}
static void test_rule(const Rule *r) {
    u64 k = rule_key(r);
    if (k == ru.tested) return;
    ru.tested = k;
    ru.hits = ru.in_inbox = ru.samples = 0;
    // All mail, not the inbox: what a rule sorts away is not there any more
    Mailbox *inbox = box_role(r->account, ROLE_INBOX);
    Query q = {.box = SMART_ALL_MAIL, .account = r->account};
    List l = mail_list(&q);
    for (int i = 0; i < l.n && i < 10000; i++) {
        Email *e = email_get(l.v[i]);
        if (!e || e->flags & F_DRAFT || !rule_matches(r, e)) continue;
        if (ru.samples < COUNT(ru.sample)) ru.sample[ru.samples++] = e->id;
        ru.hits++;
        for (int j = 0; j < e->boxes.n; j++) ru.in_inbox += inbox && e->boxes.v[j] == inbox->id;
    }
}
static void test_view(const Rule *r) {
    UI *ui = app.ui;
    pref_section("What it would catch", NULL);
    if (missing() && !ru.ifs.n) return;
    bool blank_ = false;
    for (int i = 0; i < ru.ifs.n; i++) blank_ |= ru.ifs.v[i].field != RF_ATTACH && ru.ifs.v[i].op != RO_EXISTS && !ru.ifs.v[i].value.n;
    if (blank_) { pref_note("Letters you already have that fit appear here as you write the rule."); return; }
    test_rule(r);
    const char *s = !ru.hits ? tr("None of the letters you have.") : ru.hits == 1 ? tr("1 of the letters you have.")
                  : arena_printf(&ui->frame, tr("%d letters you already have."), ru.hits);
    pref_para(pf.x, pf.w, T_BODY, ui->t->text2, s);
    pf.y += 8;
    float lh = pref_line(T_BODY);
    for (int i = 0; i < ru.samples; i++) {
        Email *e = email_get(ru.sample[i]);
        if (!e) continue;
        Rect row = pref_block(MAX(36, lh + 14));
        char when[32];
        time_short(when, sizeof when, e->date);
        const Addr *from = e->from.n ? &e->from.v[0] : &(Addr){(char *)"", (char *)""};
        stamp_view(rect(row.x, row.y + (row.h - 26) / 2, 22, 26), from, e->flags & F_SEEN ? 1 : 0, 0);
        float nw = MIN(170, row.w * .3f);
        ui_text(ui, rect(row.x + 34, row.y, nw, row.h), T_BODY_MED, ui->t->text, -1, person_name(from->email, from->name));
        ui_text(ui, rect(row.x + 46 + nw, row.y, row.w - nw - 130, row.h), T_BODY, ui->t->text2, -1, e->subject ? e->subject : "");
        ui_text(ui, rect(row.x + row.w - 76, row.y, 76, row.h), T_SMALL, ui->t->text2, 1, when);
    }
    if (ru.hits > ru.samples) { pf.y += 4; pref_para(pf.x, pf.w, T_SMALL, ui->t->text2, arena_printf(&ui->frame, tr("and %d more"), ru.hits - ru.samples)); }
    if (ru.in_inbox && ru.id && !ru.dirty) {
        pf.y += 12;
        const char *run = ru.in_inbox == 1 ? tr("Apply it to the one in the inbox") : arena_printf(&ui->frame, tr("Apply it to the %d in the inbox"), ru.in_inbox);
        if (ui_button(ui, ID("rule-run"), rect(pf.x, pf.y, ui_button_width(ui, IC_NONE, run, 0), 32), IC_NONE, run, 0)) {
            int n = rule_run(ru.id);
            ui_toast(ui, n == 1 ? tr("Applied to 1 letter") : arena_printf(&ui->frame, tr("Applied to %d letters"), n), NULL, NULL, NULL);
        }
        pf.y += 32;
    }
}

// ── The editor ──────────────────────────────────────────────────
static int select_of(Id id, Rect r, const char *const *en, const char *name, const int *values, int n, int now) { // the new value, or now
    const char *items[16];
    int at = 0;
    for (int i = 0; i < n; i++) { items[i] = tr(en[i]); if (values[i] == now) at = i; }
    bool chosen = ui_select(app.ui, id, r, items, n, &at);
    ui_access(app.ui, id, r, "combobox", name, items[at]);
    return chosen ? values[at] : now;
}
static float choice_width(const char *const *en, int n) { // so that the longest is whole
    float w = 0;
    for (int i = 0; i < n; i++) w = MAX(w, text_width_l(app.ui->d, ui_type(app.ui, T_BODY), tr(en[i]), -1));
    return ceilf(w) + 40;
}
// Beside each other as long as each has its width, then on lines of 40 under it. The last one gets what is left
static int flow(Rect r, const float *w, int n, Rect *out) {
    int line = 0;
    float x = r.x;
    for (int i = 0; i < n; i++) {
        if (i && x + w[i] > r.x + r.w) line++, x = r.x;
        out[i] = rect(x, r.y + (float)line * 40, i == n - 1 ? r.x + r.w - x : MIN(w[i], r.w), 32);
        x += w[i] + 8;
    }
    return line + 1;
}
static void box_chosen(int box, void *user) {
    int i = (int)(intptr_t)user;
    if (ru.open && i < ru.thens.n) { ru.thens.v[i].box = box; touch(); }
}
static bool if_row(int i) { // false: taken away
    UI *ui = app.ui;
    If *c = &ru.ifs.v[i];
    static const char *const fields[] = {"Sender", "Recipient", "Subject", "Text", "Mailing list", "Size", "Attachment", "Header"};
    static const int field_v[] = {RF_FROM, RF_TO, RF_SUBJECT, RF_BODY, RF_LIST, RF_SIZE, RF_ATTACH, RF_HEADER};
    static const char *const ops[] = {"contains", "does not contain", "is", "starts with", "ends with"};
    static const int op_v[] = {RO_CONTAINS, RO_NOT_CONTAINS, RO_IS, RO_STARTS, RO_ENDS};
    static const char *const size_ops[] = {"is larger than", "is smaller than"};
    static const int size_v[] = {RO_OVER, RO_UNDER};
    static const char *const head_ops[] = {"contains", "does not contain", "is", "starts with", "ends with", "is there"};
    static const int head_v[] = {RO_CONTAINS, RO_NOT_CONTAINS, RO_IS, RO_STARTS, RO_ENDS, RO_EXISTS};
    ui_push_id(ui, ID("if-%d", i));
    Rect row = pref_block(40), r = rect(row.x, row.y + 4, row.w, 32);
    bool keep = !ui_icon_button(ui, ID("drop"), cut_right(&r, 32), IC_CLOSE, tr("Remove this condition"), BTN_QUIET);
    cut_right(&r, 4);
    const bool sized = c->field == RF_SIZE, header = c->field == RF_HEADER;
    const char *const *how = sized ? size_ops : header ? head_ops : ops;
    const int *how_v = sized ? size_v : header ? head_v : op_v, how_n = sized ? COUNT(size_v) : header ? COUNT(head_v) : COUNT(op_v);
    enum { FIELD, NAME, HOW, VALUE, PARTS };
    float want[PARTS];
    Rect at[PARTS] = {0};
    int n = 0, order[PARTS];
    want[n] = MAX(MIN(150, r.w * .28f), choice_width(fields, COUNT(fields))), order[n++] = FIELD;
    if (header) want[n] = 110, order[n++] = NAME;
    if (c->field != RF_ATTACH) want[n] = MAX(MIN(170, r.w * .32f), choice_width(how, how_n)), order[n++] = HOW;
    const char *hint = sized ? tr("5 MB") : c->field == RF_FROM || c->field == RF_TO ? tr("name or address") : tr("words");
    want[n] = MAX(130, ceilf(text_width_l(ui->d, ui_type(ui, T_BODY), hint, -1)) + 28), order[n++] = VALUE; // the hint is whole
    Rect parts[PARTS];
    pf.y += 40.f * (float)(flow(r, want, n, parts) - 1);
    for (int k = 0; k < n; k++) at[order[k]] = parts[k];
    int f = select_of(ID("field"), at[FIELD], fields, tr("Condition"), field_v, COUNT(field_v), c->field);
    if (f != (int)c->field) {
        c->field = f;
        c->op = f == RF_SIZE ? RO_OVER : f == RF_ATTACH ? RO_EXISTS : RO_CONTAINS;
        if (f == RF_SIZE || f == RF_ATTACH) set(&c->value, "");
        touch();
    }
    const char *what = "";
    for (int k = 0; k < COUNT(field_v); k++) if (field_v[k] == (int)c->field) what = tr(fields[k]);
    if (c->field == RF_ATTACH) ui_text(ui, at[VALUE], T_BODY, ui->t->text2, -1, tr("is there"));
    else {
        if (c->field == RF_HEADER) {
            Rect hr = at[NAME];
            if (pref_field(ID("header"), hr, &c->header, (FieldOpt){.placeholder = "X-Header", .type = T_BODY}) & FIELD_CHANGED) touch();
            pref_name(ID("header"), hr, tr("Name of the header"), "X-Header");
        }
        int op = select_of(ID("op"), at[HOW], how, what, how_v, how_n, c->op);
        if (op != (int)c->op) { c->op = op; touch(); }
        if (c->op != RO_EXISTS) {
            if (pref_field(ID("value"), at[VALUE], &c->value, (FieldOpt){.placeholder = hint, .type = T_BODY}) & FIELD_CHANGED) touch();
            pref_name(ID("value"), at[VALUE], what, hint);
        }
    }
    ui_pop_id(ui);
    return keep;
}
static bool then_row(int i) {
    UI *ui = app.ui;
    Then *t = &ru.thens.v[i];
    static const char *const names[] = {"Move to", "Copy to", "Label", "Mark as read", "Star", "Delete", "Treat as spam", "Forward to", "Send back", "Skip the rules below"};
    static const int values[] = {RA_MOVE, RA_COPY, RA_LABEL, RA_READ, RA_STAR, RA_TRASH, RA_JUNK, RA_FORWARD, RA_REJECT, RA_STOP};
    ui_push_id(ui, ID("then-%d", i));
    Rect row = pref_block(40), r = rect(row.x, row.y + 4, row.w, 32);
    bool keep = !ui_icon_button(ui, ID("drop"), cut_right(&r, 32), IC_CLOSE, tr("Remove this action"), BTN_QUIET);
    cut_right(&r, 4);
    const bool more = t->action == RA_MOVE || t->action == RA_COPY || t->action == RA_LABEL || t->action == RA_FORWARD || t->action == RA_REJECT;
    Rect parts[2];
    pf.y += 40.f * (float)(flow(r, (float[]){MAX(MIN(220, r.w * .45f), choice_width(names, COUNT(names))), more ? 170 : 0}, more ? 2 : 1, parts) - 1);
    if (!more) parts[0].w = MIN(parts[0].w, MAX(MIN(220, r.w * .45f), choice_width(names, COUNT(names))));
    int a = select_of(ID("action"), parts[0], names, tr("Action"), values, COUNT(values), t->action);
    if (a != (int)t->action) { t->action = a; touch(); }
    if (!more) { ui_pop_id(ui); return keep; }
    Rect target = rect(parts[1].x, parts[1].y, MIN(parts[1].w, 260), 32);
    if (t->action == RA_MOVE || t->action == RA_COPY) {
        Mailbox *b = box_get(t->box);
        if (ui_button(ui, ID("box"), target, b ? box_icon(b->id) : IC_FOLDER, b ? box_title(b->id) : tr("Choose a mailbox"), BTN_LEFT_ALIGN)) pick_box(target, ru.account, 0, box_chosen, (void *)(intptr_t)i);
    } else if (t->action == RA_LABEL) {
        int n = MIN(label_count(), 64), at = -1;
        const char *items[64];
        for (int k = 0; k < n; k++) { items[k] = label_at(k)->name; if (label_at(k)->id == t->label) at = k; }
        if (!n) ui_text(ui, target, T_BODY, ui->t->text2, -1, tr("There are no labels yet"));
        else if (at < 0) { // nothing chosen yet: the first entry says so
            const char *with[65] = {tr("Choose a label")};
            memcpy(with + 1, items, (size_t)n * sizeof *items);
            int zero = 0;
            if (ui_select(ui, ID("label"), target, with, n + 1, &zero) && zero > 0) { t->label = label_at(zero - 1)->id; touch(); }
            pref_name(ID("label"), target, tr("Label"), NULL);
        } else if (ui_select(ui, ID("label"), target, items, n, &at)) { t->label = label_at(at)->id; touch(); }
        else pref_name(ID("label"), target, tr("Label"), NULL);
    } else if (t->action == RA_FORWARD) {
        if (pref_field(ID("address"), target, &t->value, (FieldOpt){.placeholder = "name@example.com", .type = T_BODY}) & FIELD_CHANGED) touch();
        pref_name(ID("address"), target, tr("Forward to"), "name@example.com");
    } else if (t->action == RA_REJECT) {
        if (pref_field(ID("reason"), target, &t->value, (FieldOpt){.placeholder = tr("Reason, for the sender"), .type = T_BODY}) & FIELD_CHANGED) touch();
    }
    ui_pop_id(ui);
    return keep;
}
static bool small_add(const char *key, const char *label) {
    UI *ui = app.ui;
    pf.y += 4;
    bool hit = ui_button(ui, ID("%s", key), rect(pf.x - 12, pf.y, ui_button_width(ui, IC_PLUS, tr(label), BTN_QUIET), 32), IC_PLUS, tr(label), BTN_QUIET);
    pf.y += 32;
    return hit;
}
static void rule_editor(void) {
    UI *ui = app.ui;
    if (pref_back(ru.id ? (ru.name.n ? text(&ru.name) : tr("Rule")) : tr("New rule"))) { editor_close(); return; }
    Rule r = as_rule();
    // The whole rule in one sentence, or what it still lacks
    const char *lack = missing();
    pref_para(pf.x, pf.w, T_BODY, ui->t->text, sentence(&r));
    pf.y += 4;
    if (lack || !ru.on) pref_para(pf.x, pf.w, T_SMALL, lack ? ui->t->warn : ui->t->text2, lack ? lack : tr("This rule is switched off."));
    pf.y += 20;
    static const char *const both[] = {"All of these are true", "Any of these is true"};
    if (ru.ifs.n > 1) {
        const char *items[] = {tr(both[0]), tr(both[1])};
        int any = ru.any;
        float w = pref_width(items, 2);
        if (ui_select(ui, ID("any"), rect(pf.x, pf.y, w, 32), items, 2, &any)) { ru.any = any; touch(); }
        ui_access(ui, ID("any"), rect(pf.x, pf.y, w, 32), "combobox", tr("Conditions"), items[any]);
        pf.y += 36;
    } else { ui_text(ui, rect(pf.x, pf.y, pf.w, pref_line(T_BODY)), T_BODY_BOLD, ui->t->text, -1, tr("If")); pf.y += pref_line(T_BODY) + 4; }
    for (int i = 0; i < ru.ifs.n; i++) if (!if_row(i)) {
        buf_free(&ru.ifs.v[i].value); buf_free(&ru.ifs.v[i].header);
        vec_del(&ru.ifs, i);
        touch();
        ui_repaint(ui);
        break;
    }
    if (small_add("add-if", "Add a condition")) { vec_push(&ru.ifs, ((If){.field = RF_SUBJECT, .op = RO_CONTAINS})); touch(); }
    pf.y += 12;
    ui_text(ui, rect(pf.x, pf.y, pf.w, pref_line(T_BODY)), T_BODY_BOLD, ui->t->text, -1, tr("Then"));
    pf.y += pref_line(T_BODY) + 4;
    for (int i = 0; i < ru.thens.n; i++) if (!then_row(i)) {
        buf_free(&ru.thens.v[i].value);
        vec_del(&ru.thens, i);
        touch();
        ui_repaint(ui);
        break;
    }
    if (small_add("add-then", "Add an action")) { vec_push(&ru.thens, ((Then){.action = RA_READ})); touch(); }
    rule_drop(&r);
    r = as_rule();
    test_view(&r);
    rule_drop(&r);
    pf.section = NULL;
    pf.y += 24;
    pf.first = false;
    if (pref_text("Name of the rule", NULL, NULL, &ru.name, "Named by what it does", MIN(280, pf.w)) & FIELD_CHANGED) touch();
    if (ru.id) {
        bool on = ru.on;
        if (pref_toggle("Use this rule", NULL, NULL, &on)) { ru.on = on; touch(); }
        if (pref_button("Delete this rule", NULL, NULL, IC_TRASH, "Delete", BTN_DANGER)) ru.ask_delete = true;
        if (ui_confirm(ui, ID("rule-ask"), &ru.ask_delete, tr("Delete this rule?"), tr("Letters it has already moved stay where they are."), tr("Delete"), true) == 1) {
            int id = ru.id;
            ru.dirty = false;
            editor_close();
            rule_delete(id);
        }
    }
}

// ── The list ────────────────────────────────────────────────────
static void sieve_view(void) {
    UI *ui = app.ui;
    pf.y += 24;
    const char *s = ru.sieve ? tr("Hide the script") : tr("Show the script");
    if (ui_button(ui, ID("sieve"), rect(pf.x - 12, pf.y, ui_button_width(ui, IC_CODE, s, BTN_QUIET), 32), IC_CODE, s, BTN_QUIET)) ru.sieve = !ru.sieve;
    pf.y += 40;
    if (!ru.sieve) return;
    pref_note("The server runs your rules as a Sieve script, also while this computer is off. This is what it was given.");
    for (int i = 0; i < pref_own_count(); i++) {
        Account *a = pref_own_at(i);
        Buf b = {0};
        rule_sieve(a->id, &b);
        if (b.n) {
            if (account_count() > 1) { pref_para(pf.x, pf.w, T_BODY_MED, ui->t->text, a->email); pf.y += 6; }
            float lh = pref_line(T_MONO), h = dl_paragraph(NULL, ui_type(ui, T_MONO), rect(0, 0, pf.w - 32, 4000), lh, 0, 0, b.p, (int)b.n);
            Rect box = pref_block(h + 24);
            dl_rect(ui->d, box, ui->t->ink, 6);
            dl_paragraph(ui->d, ui_type(ui, T_MONO), rect(box.x + 16, box.y + 12, box.w - 32, h), lh, 0, ui->t->text, arena_strndup(&ui->frame, b.p, b.n), (int)b.n);
            if (ui_icon_button(ui, ID("copy-%d", a->id), rect(box.x + box.w - 36, box.y + 4, 32, 32), IC_COPY, tr("Copy"), BTN_QUIET)) {
                clip_set(&(ClipItem){"text/plain;charset=utf-8", b.p, b.n}, 1);
                ui_toast(ui, tr("Copied"), NULL, NULL, NULL);
            }
            pf.y += 12;
        }
        buf_free(&b);
    }
}
void page_rules(void) {
    UI *ui = app.ui;
    if (pref_searching()) {
        for (int i = 0; i < rule_count(); i++) {
            Rule *r = rule_at(i);
            ui_push_id(ui, ID("rule-%d", r->id));
            if (pref_button_as(NAMED, r->name, sentence(r), "filter", IC_NONE, "Open", 0)) { settings_open(PAGE_RULES); editor_open(r, 0); }
            ui_pop_id(ui);
        }
        if (pref_button("Add a rule", NULL, "filter move automatically sort", IC_PLUS, "Add", 0)) { settings_open(PAGE_RULES); editor_open(NULL, pref_own_count() ? pref_own_at(0)->id : 0); }
        return;
    }
    if (ru.open) { rule_editor(); return; }
    int n = rule_count();
    pref_note("Rules sort new mail on the server, from top to bottom, even while this computer is off.");
    pref_gap(4);
    // Heights first: a row that is dragged pushes the others aside
    float ys[128], hs[128], lh = pref_line(T_BODY), sl = pref_line(T_SMALL), y = pf.y;
    n = MIN(n, COUNT(ys));
    for (int i = 0; i < n; i++) {
        hs[i] = 10 + lh + 2 + dl_paragraph(NULL, ui_type(ui, T_SMALL), rect(0, 0, pf.w - 100, 4000), sl, 0, 0, sentence(rule_at(i)), -1) + 10;
        ys[i] = y;
        y += hs[i];
    }
    int from = -1;
    for (int i = 0; i < n; i++) if (ru.drag && rule_at(i)->id == ru.drag) from = i;
    int to = from;
    if (from >= 0) {
        float mid = ys[from] + ru.drag_y + hs[from] / 2;
        for (to = 0; to < n - 1 && mid > ys[to] + hs[to]; to++) {}
    }
    int moved = 0, moved_to = 0;
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < n; i++) { // the dragged one last, on top
        if ((i == from) != (pass == 1)) continue;
        Rule *r = rule_at(i);
        float shift = i == from ? ru.drag_y : from >= 0 && i > from && i <= to ? -hs[from] : from >= 0 && i < from && i >= to ? hs[from] : 0;
        ui_push_id(ui, ID("rule-%d", r->id));
        if (i != from) shift = from >= 0 ? ui_anim(ui, ID("shift"), shift, .14f) : 0;
        Rect row = rect(pf.x, ys[i] + shift, pf.w, hs[i]);
        Id id = ID("row");
        Hit h = ui_hit(ui, id, row);
        if (i == from) {
            dl_shadow(ui->d, inset(row, -12, 0), 6, 16, 4, ui->t->shadow);
            dl_rect(ui->d, inset(row, -12, 0), ui->t->raised, 6);
        } else if (h.hover && from < 0) { dl_rect(ui->d, inset(row, -12, 0), ui->t->hover, 6); ui_cursor(ui, CUR_POINTER); }
        else if (i && from < 0) ui_separator(ui, rect(row.x, row.y, row.w, 1));
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(row, -12, 0), 6);
        Rect grip = rect(row.x - 6, row.y, 30, row.h);
        Hit g = ui_hit(ui, ID("grip"), grip);
        dl_icon(ui->d, IC_DRAG, row.x, row.y + 10 + (lh - 18) / 2, 18, g.hover || i == from ? ui->t->text2 : ui->t->text3);
        ui_tooltip(ui, ID("grip"), grip, tr("Drag to change the order"));
        if (g.hover || i == from) ui_cursor(ui, i == from ? CUR_GRABBING : CUR_GRAB);
        if (g.dragging) { ru.drag = r->id; ru.drag_y = g.drag_dy; }
        else if (i == from) { moved = r->id; moved_to = to; }
        // Without a mouse: alt and the arrows
        if (ui_has_focus(ui, id)) {
            if (i > 0 && ui_key(ui, KEY_UP, MOD_ALT)) moved = r->id, moved_to = i - 1;
            if (i < n - 1 && ui_key(ui, KEY_DOWN, MOD_ALT)) moved = r->id, moved_to = i + 1;
        }
        ui_text(ui, rect(row.x + 28, row.y + 10, row.w - 90, lh), T_BODY_MED, r->on ? ui->t->text : ui->t->text2, -1, r->name && *r->name ? r->name : tr("Rule"));
        dl_paragraph(ui->d, ui_type(ui, T_SMALL), rect(row.x + 28, row.y + 12 + lh, row.w - 100, 4000), sl, 0, ui->t->text2, sentence(r), -1);
        bool on = r->on;
        ui_access(ui, id, row, "button", r->name, sentence(r));
        Rect sw = rect(row.x + row.w - 36, row.y + (row.h - 20) / 2, 36, 20);
        bool turned = ui_toggle(ui, ID("on"), sw, &on);
        ui_access(ui, ID("on"), sw, "switch", arena_printf(&ui->frame, "%s: %s", tr("Use this rule"), r->name && *r->name ? r->name : tr("Rule")), on ? tr("On") : tr("Off"));
        if (turned) {
            Rule copy = *r;
            copy.on = on;
            rule_save(&copy);
            ui_pop_id(ui);
            ui_repaint(ui);
            return;
        }
        ui_pop_id(ui);
        if (h.clicked) { editor_open(r, 0); ui_repaint(ui); return; }
    }
    if (moved) { ru.drag = 0; ru.drag_y = 0; rule_move(moved, moved_to); ui_repaint(ui); }
    pf.y = y + 12;
    int account = 0;
    for (int i = 0; i < pref_own_count() && !account; i++) if (pref_own_at(i)->can_sieve || pref_own_at(i)->demo) account = pref_own_at(i)->id;
    if (!account && pref_own_count()) pref_note("Your mail server does not run rules. Ask whoever looks after it to turn on Sieve.");
    const char *add = tr("Add a rule");
    if (ui_button(ui, ID("rule-add"), rect(pf.x, pf.y, ui_button_width(ui, IC_PLUS, add, n ? 0 : BTN_PRIMARY), 32), IC_PLUS, add, (n ? 0 : BTN_PRIMARY) | (account ? 0 : BTN_DISABLED)))
        editor_open(NULL, account);
    pf.y += 32;
    if (n) sieve_view();
}
