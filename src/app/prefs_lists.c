// Labels, templates and the vacation reply.
#include "app/prefs.h"
#include "base/loop.h"
#include "pim/pim.h"
#include <time.h>

static const char *text(const Buf *b) { return b->p ? b->p : ""; }
static void set(Buf *b, const char *s) {
    b->n = 0;
    if (b->p) b->p[0] = 0;
    if (s) buf_str(b, s);
}

// ── Labels ──────────────────────────────────────────────────────
static struct { int id; Buf name; Buf fresh; int ask; bool asking; } la;
static void label_write(void) {
    Label *l = la.id ? label_get(la.id) : NULL;
    if (l && la.name.n && !str_eq(l->name, la.name.p)) label_update(l->id, la.name.p, l->color);
    la.id = 0;
}
static void label_add(void) {
    if (!la.fresh.n) return;
    label_create(la.fresh.p, pref_inks[label_count() % 8]);
    set(&la.fresh, "");
}
void page_labels(void) {
    UI *ui = app.ui;
    if (pref_searching()) {
        for (int i = 0; i < label_count(); i++) if (pref_button_as(NAMED, label_at(i)->name, NULL, "label tag colour", IC_NONE, "Open", 0)) settings_open(PAGE_LABELS);
        if (pref_button("Add a label", NULL, "tag colour", IC_PLUS, "Add", 0)) { settings_open(PAGE_LABELS); ui_focus(ui, ID("label-new")); }
        return;
    }
    pref_note("A letter can carry several labels. The colour shows in the list.");
    pref_gap(4);
    for (int i = 0; i < label_count(); i++) {
        Label *l = label_at(i);
        const int row_id = l->id;
        ui_push_id(ui, ID("label-%d", row_id));
        Rect row = pref_block(44);
        if (i) ui_separator(ui, rect(row.x, row.y, row.w, 1));
        u32 c = l->color;
        if (pref_swatch_button(ID("colour"), rect(row.x - 6, row.y + 6, 32, 32), &c)) label_update(l->id, l->name, c), l = label_get(row_id); // the change puts another in its place
        const char *of = arena_strndup(&ui->frame, l->name, strlen(l->name));
        ui_access(ui, ID("colour"), rect(row.x - 6, row.y + 6, 32, 32), "button", arena_printf(&ui->frame, "%s: %s", tr("Colour"), of), NULL);
        Id id = ID("name");
        static Buf show; // the fields that are not being edited
        bool mine = la.id == l->id;
        if (!mine) set(&show, l->name);
        int f = pref_field(id, rect(row.x + 28, row.y + 6, row.w - 80, 32), mine ? &la.name : &show, (FieldOpt){.borderless = true, .type = T_BODY});
        ui_access(ui, id, rect(row.x + 28, row.y + 6, row.w - 80, 32), "text", tr("Name of the label"), NULL);
        if (!mine && ui_has_focus(ui, id)) { label_write(); l = label_get(row_id); la.id = l->id; set(&la.name, text(&show)); }
        if (mine && f & FIELD_ENTER) { label_write(); l = label_get(row_id); ui_focus(ui, 0); }
        else if (mine && f & FIELD_ESC) la.id = 0;
        else if (mine && f & FIELD_BLUR) label_write(), l = label_get(row_id);
        Rect dr = rect(row.x + row.w - 32, row.y + 6, 32, 32);
        bool drop = ui_icon_button(ui, ID("delete"), dr, IC_TRASH, tr("Delete this label"), BTN_QUIET);
        ui_access(ui, ID("delete"), dr, "button", arena_printf(&ui->frame, "%s: %s", tr("Delete this label"), of), NULL);
        ui_pop_id(ui);
        if (drop) la.ask = l->id, la.asking = true;
    }
    Rect row = pref_block(52);
    const char *add = tr("Add");
    float bw = ui_button_width(ui, IC_NONE, add, 0);
    Rect in = rect(row.x, row.y + 12, MIN(320, row.w - bw - 8), 32);
    int f = pref_field(ID("label-new"), in, &la.fresh, (FieldOpt){.placeholder = tr("New label"), .icon = IC_PLUS, .type = T_BODY});
    if (ui_button(ui, ID("label-add"), rect(in.x + in.w + 8, in.y, bw, 32), IC_NONE, add, la.fresh.n ? 0 : BTN_DISABLED) || f & FIELD_ENTER) label_add();
    Label *gone = la.asking ? label_get(la.ask) : NULL;
    const char *q = gone ? arena_printf(&ui->frame, tr("Delete the label %s?"), gone->name) : "";
    if (ui_confirm(ui, ID("label-ask"), &la.asking, q, tr("The letters that carry it stay where they are."), tr("Delete"), true) == 1 && gone) label_delete(la.ask);
}

// ── Templates ───────────────────────────────────────────────────
static struct { bool open; int id; Buf name, subject, key; Editor *body; bool dirty, ask; int timer; } te;
static void template_write(void) {
    if (te.timer) loop_cancel(te.timer);
    te.timer = 0;
    if (!te.dirty || !te.open || (!te.name.n && !te.subject.n && !te.key.n && editor_empty(te.body))) return;
    Buf html = {0};
    editor_html(te.body, &html);
    if (cfg.photo_place) photo_places_in_text(&html);
    const char *name = te.name.n ? te.name.p : te.subject.n ? te.subject.p : te.key.n ? te.key.p : tr("Untitled");
    te.id = template_save(te.id, name, text(&te.subject), html.p ? html.p : "", text(&te.key));
    te.dirty = false;
    buf_free(&html);
}
static void on_template_timer(void *user) { (void)user; te.timer = 0; template_write(); }
static void template_touch(void) {
    te.dirty = true;
    if (te.timer) loop_cancel(te.timer);
    te.timer = loop_timer(.8, on_template_timer, NULL);
}
static void template_close(void) {
    template_write();
    if (te.body) editor_free(te.body);
    te.body = NULL;
    te.open = te.dirty = false;
    te.id = 0;
}
static void template_open(const Template *t) {
    template_close();
    te.open = true;
    te.id = t ? t->id : 0;
    set(&te.name, t ? t->name : "");
    set(&te.subject, t ? t->subject : "");
    set(&te.key, t ? t->shortcut : "");
    te.body = editor_new(true);
    if (t && t->html) editor_set_html(te.body, t->html, (int)strlen(t->html));
}
static void template_page(void) {
    UI *ui = app.ui;
    if (pref_back(te.name.n ? te.name.p : tr("New template"))) { template_close(); return; }
    float w = MIN(320, pf.w);
    pf.first = true;
    if (pref_text("Name", NULL, NULL, &te.name, "For example: Directions to the office", w) & FIELD_CHANGED) template_touch();
    if (pref_text("Short name", "Type ; and this name in a letter to put the text in.", NULL, &te.key, "directions", MIN(180, pf.w)) & FIELD_CHANGED) template_touch();
    if (pref_text("Subject", "Used when the letter has none.", NULL, &te.subject, NULL, w) & FIELD_CHANGED) template_touch();
    pf.y += 8;
    if (pref_rich(ID("template-body"), te.body, 200, "Text", "Dear {first name},")) template_touch();
    pf.y += 8;
    pref_para(pf.x, pf.w, T_SMALL, ui->t->text2, tr("{first name}, {name}, {date} and {my name} are filled in when the text is used."));
    pf.y += 20;
    if (te.id) {
        const char *s = tr("Delete this template");
        if (ui_button(ui, ID("template-delete"), rect(pf.x, pf.y, ui_button_width(ui, IC_TRASH, s, BTN_DANGER), 32), IC_TRASH, s, BTN_DANGER)) te.ask = true;
        pf.y += 32;
        if (ui_confirm(ui, ID("template-ask"), &te.ask, tr("Delete this template?"), "", tr("Delete"), true) == 1) {
            int id = te.id;
            te.dirty = false;
            template_close();
            template_delete(id);
        }
    }
}
void page_templates(void) {
    UI *ui = app.ui;
    if (pref_searching()) {
        for (int i = 0; i < template_count(); i++) {
            Template *t = template_at(i);
            if (pref_button_as(NAMED, t->name, NULL, "template snippet text", IC_NONE, "Open", 0)) { settings_open(PAGE_TEMPLATES); template_open(t); }
        }
        if (pref_button("Add a template", NULL, "snippet text", IC_PLUS, "Add", 0)) { settings_open(PAGE_TEMPLATES); template_open(NULL); }
        return;
    }
    if (te.open) { template_page(); return; }
    pref_note("Texts you write often. Put one into a letter from the toolbar, or by typing ; and its short name.");
    pref_gap(4);
    float lh = pref_line(T_BODY), sl = pref_line(T_SMALL), rh = lh + sl + 22;
    for (int i = 0; i < template_count(); i++) {
        Template *t = template_at(i);
        Rect row = pref_block(rh);
        Id id = ID("template-%d", t->id);
        Hit h = ui_hit(ui, id, row);
        if (h.hover) { dl_rect(ui->d, inset(row, -12, 0), ui->t->hover, 6); ui_cursor(ui, CUR_POINTER); }
        else if (i) ui_separator(ui, rect(row.x, row.y, row.w, 1));
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(row, -12, 0), 6);
        ui_text(ui, rect(row.x, row.y + 10, row.w * .6f, lh), T_BODY_MED, ui->t->text, -1, t->name);
        ui_text(ui, rect(row.x, row.y + 12 + lh, row.w - 32, sl), T_SMALL, ui->t->text2, -1, t->subject && *t->subject ? t->subject : tr("No subject"));
        if (t->shortcut && *t->shortcut) ui_textf(ui, rect(row.x + row.w * .6f, row.y + 10, row.w * .4f - 32, lh), T_MONO, ui->t->text2, 1, ";%s", t->shortcut);
        dl_icon(ui->d, IC_CHEVRON_RIGHT, row.x + row.w - 20, row.y + rh / 2 - 9, 18, ui->t->text3);
        ui_access(ui, id, row, "button", t->name, NULL);
        if (h.clicked) template_open(t);
        if (te.open) return;
    }
    pref_gap(12);
    const char *add = tr("Add a template");
    int look = template_count() ? 0 : BTN_PRIMARY;
    if (ui_button(ui, ID("template-add"), rect(pf.x, pf.y, ui_button_width(ui, IC_PLUS, add, look), 32), IC_PLUS, add, look)) template_open(NULL);
    pf.y += 32;
}

// ── Automatic reply ──────────────────────────────────────────────
static struct { int account; Buf subject; Editor *body; bool on, dated, dirty; i64 from, to; int timer; } va;
static void vacation_write(void) {
    if (va.timer) loop_cancel(va.timer);
    va.timer = 0;
    if (!va.dirty || !va.account) return;
    Buf t = {0};
    editor_text(va.body, &t);
    Vacation v = {.on = va.on, .from = va.dated ? va.from : 0, .to = va.dated ? va.to : 0, .subject = (char *)text(&va.subject), .text = t.p ? t.p : (char *)""};
    vacation_set(va.account, &v);
    va.dirty = false;
    buf_free(&t);
}
static void on_vacation_timer(void *user) { (void)user; va.timer = 0; vacation_write(); }
static void vacation_touch(bool now) {
    va.dirty = true;
    if (va.timer) loop_cancel(va.timer);
    va.timer = loop_timer(now ? .05 : .8, on_vacation_timer, NULL);
}
static i64 day_edge(i64 t, bool end) { // the first or last second of its day
    time_t v = (time_t)t;
    struct tm tm;
    localtime_r(&v, &tm);
    tm.tm_hour = end ? 23 : 0;
    tm.tm_min = tm.tm_sec = end ? 59 : 0;
    tm.tm_isdst = -1;
    return mktime(&tm);
}
static void vacation_load(int account) {
    vacation_write();
    va.account = account;
    Vacation *v = vacation_get(account);
    va.on = v && v->on;
    va.dated = v && (v->from || v->to);
    i64 now = time(NULL);
    va.from = v && v->from ? v->from : day_edge(now, false);
    va.to = v && v->to ? v->to : day_edge(now + 7 * 86400, true);
    set(&va.subject, v ? v->subject : "");
    if (!va.body) va.body = editor_new(false);
    const char *s = v && v->text ? v->text : "";
    editor_set_text(va.body, s, (int)strlen(s));
}
void page_vacation(void) {
    UI *ui = app.ui;
    if (!pref_own_count()) return;
    if (!va.account || !account_get(va.account)) { va.dirty = false; vacation_load(pref_own_at(0)->id); }
    if (!pf.needle) {
        pref_note("While you are away the server replies to new mail with this text, once to each person.");
        pref_gap(4);
        if (pref_own_count() > 1) {
            const char *names[16];
            int n = MIN(pref_own_count(), 16), at = 0;
            for (int i = 0; i < n; i++) { names[i] = pref_own_at(i)->email; if (pref_own_at(i)->id == va.account) at = i; }
            pf.first = true;
            if (pref_select("Account", NULL, NULL, names, n, &at)) vacation_load(pref_own_at(at)->id);
        }
    }
    Account *a = account_get(va.account);
    if (a && !a->can_vacation && !a->demo) { pref_note("This mail server cannot reply for you."); return; }
    if (pref_toggle("Reply while I am away", NULL, "vacation holiday out of office auto reply", &va.on)) vacation_touch(true);
    if (pf.needle) return;
    if (va.on && editor_empty(va.body)) { pref_para(pf.x, pf.w, T_SMALL, ui->t->warn, tr("Write a text below; nothing is sent without one.")); pf.y += 8; }
    if (pref_toggle("Only between two dates", NULL, NULL, &va.dated)) vacation_touch(true);
    if (va.dated) {
        Rect c;
        i64 d = va.from;
        if (pref_row("First day", NULL, NULL, pref_date_width(), &c) && pref_date(ID("vacation-from"), c, "First day", &d)) {
            va.from = day_edge(d, false);
            if (va.to < va.from) va.to = day_edge(va.from, true);
            vacation_touch(true);
        }
        d = va.to;
        if (pref_row("Last day", NULL, NULL, pref_date_width(), &c) && pref_date(ID("vacation-to"), c, "Last day", &d)) {
            va.to = day_edge(d, true);
            if (va.from > va.to) va.from = day_edge(va.to, false);
            vacation_touch(true);
        }
        i64 now = time(NULL);
        if (va.on && va.to < now) { pref_para(pf.x, pf.w, T_SMALL, ui->t->warn, tr("The last day has passed, so no replies are sent.")); pf.y += 8; }
    }
    if (pref_text("Subject", NULL, NULL, &va.subject, "I am away", MIN(360, pf.w)) & FIELD_CHANGED) vacation_touch(false);
    pf.y += 4;
    EditOpt opt = {.placeholder = tr("I am back on Monday. If it cannot wait, write to my colleague Ana."), .type = T_BODY};
    float need = MAX(140, editor_height(ui, va.body, pf.w - 24, opt) + 24);
    Rect box = pref_block(need);
    bool focused = ui_has_focus(ui, ID("vacation-text"));
    dl_rect(ui->d, box, ui->t->hover, 6);
    pref_frame(box, focused);
    ui_drop_for(ui, 5ull << 60 | (u32)va.account); // one editor for all accounts
    if (pref_editor(ID("vacation-text"), va.body, inset(box, 12, 12), opt)) vacation_touch(false);
    ui_drop_for(ui, 0);
    pref_name(ID("vacation-text"), box, tr("Text"), opt.placeholder);
}
void lists_leave(void) {
    label_write();
    if (te.open) template_close();
    vacation_write();
    va.account = 0;
}
