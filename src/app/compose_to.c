// Who a letter goes to and who it comes from: tokens with small stamps,
// completion, dragging between fields, and the stamp on the letter itself.
#include "app/compose.h"
#include "pim/pim.h"
#include <math.h>
#include <time.h>

enum { TOKEN_H = 26, LINE = 32 };
typedef struct { int num, field, a, b; } Dragged;

// ── Addresses ───────────────────────────────────────────────────
Addrs *field_addrs(Composer *c, int f) { return f == FL_TO ? &c->d.to : f == FL_CC ? &c->d.cc : f == FL_BCC ? &c->d.bcc : &c->d.reply_to; }
int recipients(const Composer *c) { return c->d.to.n + c->d.cc.n + c->d.bcc.n; }
void addr_add(Addrs *a, const char *name, const char *email) {
    for (int i = 0; i < a->n; i++) if (str_ieq(a->v[i].email, email)) return;
    Addr x = {name && *name ? xstrdup(name) : NULL, xstrdup(email)};
    vec_push(a, x);
}
void addr_remove(Addrs *a, int i) {
    if (i < 0 || i >= a->n) return;
    free(a->v[i].name), free(a->v[i].email);
    vec_del(a, i);
}
Image *contact_photo(const char *email) {
    const Contact *k = email && *email ? contact_by_email(email) : NULL;
    return k ? k->photo : NULL;
}

// How many letters apart two words are; a swap counts once. Short words only
static int distance(const char *a, const char *b) {
    int n = (int)strlen(a), m = (int)strlen(b), d[34][34];
    if (n > 32 || m > 32) return 99;
    for (int i = 0; i <= n; i++) d[i][0] = i;
    for (int j = 0; j <= m; j++) d[0][j] = j;
    for (int i = 1; i <= n; i++)
        for (int j = 1; j <= m; j++) {
            int v = MIN(MIN(d[i - 1][j], d[i][j - 1]) + 1, d[i - 1][j - 1] + (a[i - 1] != b[j - 1]));
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) v = MIN(v, d[i - 2][j - 2] + 1);
            d[i][j] = v;
        }
    return d[n][m];
}
bool addr_better(const char *email, char *out, int n) {
    static const char *const known[] = {"gmail.com", "googlemail.com", "hotmail.com", "outlook.com", "yahoo.com", "icloud.com", "live.com", "proton.me",
                                        "protonmail.com", "mail.ru", "yandex.ru", "gmx.de", "gmx.net", "web.de", "t-online.de", "me.com", "aol.com", "fastmail.com"};
    const char *at = email ? strrchr(email, '@') : NULL;
    if (!at || at == email) return false;
    char dom[64];
    int k = 0;
    for (const char *p = at + 1; *p && k < 63; p++) dom[k++] = (char)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p);
    dom[k] = 0;
    for (int i = 0; i < COUNT(known); i++) if (!strcmp(dom, known[i])) return false;
    if (contact_by_email(email)) return false; // a person we know may live at gmai.com
    const char *best = NULL;
    for (int i = 0; i < COUNT(known) && !best; i++) {
        int len = (int)strlen(known[i]), far = distance(dom, known[i]);
        if (far == 1 && len >= 8) best = known[i];
        if (far == 2 && len >= 9 && dom[0] == known[i][0]) best = known[i];
    }
    if (!best) return false;
    snprintf(out, (size_t)n, "%.*s@%s", (int)(at - email), email, best);
    return true;
}

// Takes apart anything people paste or type: "Ana <a@x.ge>, b@y.ge", one to a line, or just words with @ in them
bool field_paste(Composer *c, int field, const char *s) {
    Addrs *to = field_addrs(c, field), read = {0};
    const int before = to->n;
    addrs_read(s, &read);
    for (int i = 0; i < read.n; i++) addr_add(to, read.v[i].name, read.v[i].email);
    addrs_free(&read);
    if (to->n == before) return false;
    compose_touch(c);
    return true;
}
void field_commit(Composer *c, int f) {
    Buf *in = &c->f[f].in;
    if (!in->n) return;
    char *s = xstrdup(in->p);
    in->n = 0, in->p[0] = 0;
    field_paste(c, f, s);
    free(s);
}

// ── Suggestions ─────────────────────────────────────────────────
typedef struct { Addr a; const Contact *group; } Hint;
static int suggestions(Composer *c, const char *prefix, Hint *out, int max) {
    Addr found[24];
    int n = 0, k = contact_complete_to(prefix, found, COUNT(found)), groups = 0;
    const Contact *in_groups[2];
    for (int i = 0; i < contact_count() && groups < COUNT(in_groups); i++) {
        const Contact *g = contact_at(i);
        if (g->is_group && g->members.n && g->name && str_ifind(g->name, prefix)) in_groups[groups++] = g;
    }
    for (int i = 0; i < k && n < max - groups; i++) {
        if (!found[i].email || !*found[i].email) continue;
        bool there = false;
        for (int f = 0; f < 3; f++) {
            const Addrs *a = field_addrs(c, f);
            for (int j = 0; j < a->n; j++) there |= str_ieq(a->v[j].email, found[i].email);
        }
        for (int j = 0; j < n; j++) there |= str_ieq(out[j].a.email, found[i].email);
        if (!there) out[n++] = (Hint){.a = found[i]};
    }
    for (int i = 0; i < groups && n < max; i++) out[n++] = (Hint){.a = {in_groups[i]->name, NULL}, .group = in_groups[i]};
    // Who is called exactly what was typed comes first, a group as well: Enter takes the first
    prefix += strspn(prefix, " ");
    size_t len = strlen(prefix);
    while (len && prefix[len - 1] == ' ') len--;
    for (int i = 0, top = 0; i < n && len; i++) {
        const char *name = out[i].a.name;
        if (!name || strlen(name) != len || !str_istarts(prefix, name)) continue;
        Hint h = out[i];
        memmove(out + top + 1, out + top, (size_t)(i - top) * sizeof *out);
        out[top++] = h;
    }
    return n;
}
static void take(Composer *c, int f, const Hint *h) {
    Addrs *to = field_addrs(c, f);
    if (h->group) {
        int without = 0;
        char who[200] = "", said[300];
        for (int i = 0; i < h->group->members.n; i++) {
            const Contact *m = contact_get(h->group->members.v[i]);
            if (m && m->emails.n) addr_add(to, m->name, m->emails.v[0].value);
            else if (m && !without++) snprintf(who, sizeof who, "%.150s", m->name ? m->name : "");
        }
        if (without == 1 && *who) snprintf(said, sizeof said, tr("%s has no address, and does not get this letter."), who);
        else snprintf(said, sizeof said, tr("%d people of this group have no address, and do not get this letter."), without);
        if (without && c->ui) ui_toast(c->ui, said, NULL, NULL, NULL);
    } else addr_add(to, h->a.name, h->a.email);
    c->f[f].in.n = 0;
    if (c->f[f].in.p) c->f[f].in.p[0] = 0;
    compose_touch(c);
}
// Is there a whole address in it? "a@b.ge", "Ana <a@b.ge", "Ana a@b.ge", "mailto:a@b.ge"
static bool whole_address(const char *typed) {
    Addrs a = {0};
    addrs_read(typed, &a);
    const bool ok = a.n && addr_valid(a.v[a.n - 1].email);
    addrs_free(&a);
    return ok;
}
// A letter must never go to somebody else than was written: a whole address stands as it is, and a
// piece of one is only completed to an address that begins with it
int suggested(const char *typed, const Addr *v, int n) {
    typed += strspn(typed, " ");
    if (!n || whole_address(typed)) return -1;
    if (!strchr(typed, '@')) return 0;
    for (int i = 0; i < n; i++) if (v[i].email && str_istarts(v[i].email, typed)) return i;
    return -1;
}
// Text with the part that was typed standing out
static void marked(UI *ui, Rect r, Type t, Type strong, Color col, Color strong_col, const char *s, const char *needle) {
    TextStyle a = ui_type(ui, t), b = ui_type(ui, strong);
    float y = r.y + r.h / 2 + a.size * .36f, x = r.x;
    const char *hit = needle && *needle ? str_ifind(s, needle) : NULL, *end = hit;
    for (const char *q = needle; hit && *q && *end;) { utf8_next(&q, q + strlen(q)); utf8_next(&end, end + strlen(end)); }
    dl_push_clip(ui->d, r, 0);
    if (hit) {
        x += dl_text(ui->d, a, x, y, col, s, (int)(hit - s));
        x += dl_text(ui->d, b, x, y, strong_col, hit, (int)(end - hit));
        dl_text(ui->d, a, x, y, col, end, (int)strlen(end));
    } else dl_label(ui->d, a, r, -1, col, s, (int)strlen(s));
    dl_pop_clip(ui->d);
}
static void small_stamp(UI *ui, Rect r, const Addr *a) {
    char letters[12];
    addr_letters(a, letters);
    dl_stamp(ui->d, r, a->email, letters, 0, 0, contact_photo(a->email), ui->t->dark);
}

// ── One field ───────────────────────────────────────────────────
static const char *const labels[FL_N] = {"To", "Cc", "Bcc", "Reply to"};
float label_width(Composer *c, UI *ui) { // one column for all lines, as wide as its longest word
    float w = 44;
    for (int f = 0; f <= FL_N; f++) {
        if (f == FL_REPLY && !c->f[f].shown) continue;
        w = MAX(w, ceilf(text_width_l(ui->d, ui_type(ui, T_BODY), f == FL_N ? tr("From") : tr(labels[f]), -1)));
    }
    return MIN(w, 120) + 12;
}
static Id input_id(Composer *c, int f) { return comp_id(c, f == FL_TO ? "to" : f == FL_CC ? "cc" : f == FL_BCC ? "bcc" : "reply"); }
static const char *token_name(const Addr *a) { return person_name(a->email, a->name); }
static float token_width(UI *ui, const Addr *a, float max) {
    float w = text_width_l(ui->d, ui_type(ui, T_BODY), token_name(a), -1) + 24 + 10;
    return CLAMP(w, 40, max);
}
static void select_none(ToField *f) { f->sel_a = f->sel_b = -1; }
static void remove_selected(Composer *c, int f) {
    ToField *t = &c->f[f];
    int lo = MIN(t->sel_a, t->sel_b), hi = MAX(t->sel_a, t->sel_b);
    Addrs *a = field_addrs(c, f);
    for (int i = MIN(hi, a->n - 1); i >= lo && i >= 0; i--) addr_remove(a, i);
    select_none(t);
    compose_touch(c);
}
static void edit_token(Composer *c, UI *ui, int f, int i) {
    Addrs *a = field_addrs(c, f);
    if (i < 0 || i >= a->n) return;
    field_commit(c, f);
    ToField *t = &c->f[f];
    if (addr_valid(a->v[i].email)) addrs_format(&(Addrs){&a->v[i], 1, 1}, false, &t->in); // read again it is the same one (656)
    else buf_str(&t->in, a->v[i].email);
    addr_remove(a, i);
    select_none(t);
    t->dismissed = true;
    ui_focus(ui, input_id(c, f));
    compose_touch(c);
}
static void copy_selected(Composer *c, int f) {
    ToField *t = &c->f[f];
    Addrs *a = field_addrs(c, f), part = {0};
    for (int i = MIN(t->sel_a, t->sel_b); i <= MAX(t->sel_a, t->sel_b) && i < a->n; i++) vec_push(&part, a->v[i]);
    Buf b = {0};
    addrs_format(&part, false, &b);
    if (b.n) clip_set(&(ClipItem){"text/plain;charset=utf-8", b.p, b.n}, 1);
    buf_free(&b);
    vec_free(&part);
}

// Keys that mean the tokens, looked at before the field gets them
static void token_keys(Composer *c, UI *ui, int f) {
    ToField *t = &c->f[f];
    int n = field_addrs(c, f)->n;
    if (t->in.n) { select_none(t); return; }
    if (t->sel_b >= n) select_none(t);
    if (!n) return;
    bool on = t->sel_b >= 0;
    if (ui_key(ui, KEY_BACKSPACE, 0)) { if (on) remove_selected(c, f); else t->sel_a = t->sel_b = n - 1; }
    else if (on && ui_key(ui, KEY_DELETE, 0)) remove_selected(c, f);
    else if (ui_key(ui, KEY_LEFT, 0)) t->sel_a = t->sel_b = on ? MAX(t->sel_b - 1, 0) : n - 1;
    else if (on && ui_key(ui, KEY_RIGHT, 0)) { if (t->sel_b + 1 < n) t->sel_a = ++t->sel_b; else select_none(t); }
    else if (ui_key(ui, KEY_LEFT, MOD_SHIFT)) { if (on) t->sel_b = MAX(t->sel_b - 1, 0); else t->sel_a = t->sel_b = n - 1; }
    else if (on && ui_key(ui, KEY_RIGHT, MOD_SHIFT)) t->sel_b = MIN(t->sel_b + 1, n - 1);
    else if (ui_key(ui, 'a', MOD_CTRL)) t->sel_a = 0, t->sel_b = n - 1;
    else if (on && ui_key(ui, 'c', MOD_CTRL)) copy_selected(c, f);
    else if (on && ui_key(ui, 'x', MOD_CTRL)) { copy_selected(c, f); remove_selected(c, f); }
    else if (on && t->sel_a == t->sel_b && ui_key(ui, KEY_ENTER, 0)) edit_token(c, ui, f, t->sel_a);
}

static void suggest_view(Composer *c, UI *ui, int f, Rect anchor, const Hint *h, int n) {
    ToField *t = &c->f[f];
    Id pop = comp_id(c, f == FL_TO ? "suggest-to" : f == FL_CC ? "suggest-cc" : f == FL_BCC ? "suggest-bcc" : "suggest-reply");
    if (!n) { ui_popup_close(ui, pop); t->listed = false; return; }
    if (!t->listed) { ui_popup_open(ui, pop, anchor); t->listed = true; }
    Rect b;
    int chosen = -1;
    Id active = 0;
    const float lh = ui_line(ui, 18), rh = 10 + 2 * lh;
    if (!ui_popup_begin(ui, pop, 340, (float)n * rh + 12, &b)) { // Esc or a click elsewhere: until something else is typed
        t->dismissed = true, t->listed = false;
        return;
    }
    for (int i = 0; i < n; i++) {
        Rect r = {b.x + 6, b.y + 6 + (float)i * rh, b.w - 12, rh};
        Id id = ui_id(ui, "suggest-%d", i);
        Hit hit = ui_hit(ui, id, r);
        if (hit.clicked) chosen = i;
        if (i == t->row) active = id;
        if (i == t->row) dl_rect(ui->d, r, ui->t->select, 6);
        else if (hit.hover) dl_rect(ui->d, r, ui->t->hover, 6);
        const char *name = h[i].group ? h[i].a.name : h[i].a.name && *h[i].a.name ? h[i].a.name : h[i].a.email;
        Rect text = {r.x + 46, r.y + 5, r.w - 54, lh};
        if (h[i].group) dl_icon(ui->d, IC_PEOPLE, r.x + 12, r.y + rh / 2 - 10, 20, ui->t->text2);
        else small_stamp(ui, (Rect){r.x + 9, r.y + rh / 2 - 16, 27, 32}, &h[i].a);
        marked(ui, text, T_BODY, T_BODY_BOLD, ui->t->text, ui->t->text, name, t->in.p);
        text.y += lh;
        if (h[i].group) ui_textf(ui, text, T_SMALL, ui->t->text2, -1, h[i].group->members.n == 1 ? tr("%d person") : tr("%d people"), h[i].group->members.n);
        else if (name != h[i].a.email) marked(ui, text, T_SMALL, T_SMALL, ui->t->text2, ui->t->text, h[i].a.email, t->in.p);
        ui_access(ui, id, r, "option", name, h[i].a.email);
    }
    if (t->row >= 0 && t->row < n) ui_access_active(ui, input_id(c, f), active);
    ui_popup_end(ui);
    if (chosen >= 0) {
        take(c, f, &h[chosen]);
        ui_popup_close(ui, pop);
        ui_focus(ui, input_id(c, f));
    }
}

enum { TK_EDIT = 1, TK_COPY, TK_REMOVE, TK_CARD, TK_BETTER, TK_MOVE }; // TK_MOVE + field

// Draws the field, or with draw false only measures it
float field_view(Composer *c, UI *ui, int f, Rect r, bool draw) {
    const Theme *th = ui->t;
    ToField *t = &c->f[f];
    Addrs *a = field_addrs(c, f);
    Id in = input_id(c, f);
    bool focus = ui_has_focus(ui, in), addressing = c->addressing; // while any of the lines is worked in, none of them folds: nothing jumps
    if (!t->in.p) buf_str(&t->in, "");

    // Places, line by line; many people fold away while the cursor is elsewhere
    float label_w = label_width(c, ui), left = r.x + label_w, right = r.x + r.w, x = left, y = 0;
    static Rect at[512];
    int n = MIN(a->n, COUNT(at)), shown = n;
    for (int i = 0; i < n; i++) {
        float w = token_width(ui, &a->v[i], right - left);
        if (x > left && x + w > right) x = left, y += LINE;
        if (!addressing && y >= LINE * 2) { shown = i; break; }
        at[i] = (Rect){x, r.y + y + (LINE - TOKEN_H) / 2, w, TOKEN_H};
        x += w + 6;
    }
    char more[48] = "";
    if (shown < n) { // room for "and 12 more" at the end of the second line
        snprintf(more, sizeof more, tr("and %d more"), a->n - shown);
        x = at[shown - 1].x + at[shown - 1].w + 6, y = LINE;
        float w = text_width_l(ui->d, ui_type(ui, T_BODY), more, -1) + 12;
        while (shown > 1 && x + w > right) {
            shown--;
            x = at[shown].x;
            y = at[shown].y - r.y - (LINE - TOKEN_H) / 2;
            snprintf(more, sizeof more, tr("and %d more"), a->n - shown);
        }
    } else {
        float need = t->in.n ? MAX(120, text_width_l(ui->d, ui_type(ui, T_BODY), t->in.p, (int)t->in.n) + 24) : 24; // room to type comes with typing
        if (x > left && x + MIN(need, right - left) > right && (addressing || t->in.n)) x = left, y += LINE;
    }
    float h = y + LINE;
    if (!draw) return h;
    t->r = (Rect){r.x, r.y, r.w, h};

    // Dropping a person here
    bool over = ui_drag_over(ui, t->r, "recipient");
    if (over) {
        Rect row = {r.x - 8, r.y, r.w + 8, h};
        dl_rect(ui->d, row, th->hover, 6);
        ui_frame(ui, row, 6, 1.5f);
    }
    size_t size;
    const Dragged *drop = ui_drop(ui, t->r, "recipient", &size);
    if (drop && size == sizeof *drop) {
        Composer *from = compose_by_num(drop->num);
        if (from && (from != c || drop->field != f)) {
            Addrs *src = field_addrs(from, drop->field);
            for (int i = drop->a; i <= drop->b && i < src->n; i++) addr_add(a, src->v[i].name, src->v[i].email);
            for (int i = MIN(drop->b, src->n - 1); i >= drop->a; i--) addr_remove(src, i);
            select_none(&from->f[drop->field]);
            select_none(t);
            compose_touch(from), compose_touch(c);
            c->f[f].shown = true;
        }
        return h; // drawn anew in the next frame
    }

    // The label and the empty rest of the row put the cursor into the field
    Id back = ui_id(ui, "row-%d", f);
    if (ui_hit(ui, back, t->r).pressed) { ui_focus(ui, in); select_none(t); }
    if (ui_hover(ui, back, t->r)) ui_cursor(ui, CUR_TEXT);
    ui_text(ui, (Rect){r.x, r.y, label_w, LINE}, T_BODY, th->text2, -1, tr(labels[f]));

    Id menu = ui_id(ui, "token-menu-%d", f);
    static int menu_at;
    int lo = MIN(t->sel_a, t->sel_b), hi = MAX(t->sel_a, t->sel_b), gone = -1, edit = -1;
    for (int i = 0; i < shown; i++) {
        const Addr *who = &a->v[i];
        Rect k = at[i];
        Id id = ui_id(ui, "token-%d-%d", f, i);
        Hit hit = ui_hit(ui, id, k);
        bool sel = i >= lo && i <= hi && lo >= 0, valid = addr_valid(who->email);
        char better[256], tip[600];
        bool odd = valid && addr_better(who->email, better, sizeof better);
        const char *name = token_name(who);
        dl_rect(ui->d, k, sel ? th->accent_soft : hit.hover ? th->press : th->hover, 6);
        if (sel) dl_border(ui->d, k, th->accent_line, 6, 1);
        if (!valid || odd) dl_icon(ui->d, IC_WARNING, k.x + 5, k.y + 5, 16, valid ? th->warn : th->danger);
        else small_stamp(ui, (Rect){k.x + 5, k.y + 4, 15, 18}, who);
        bool cross = hit.hover && !ui_dragging(ui, "recipient"); // it stands where the name ends
        dl_push_clip(ui->d, (Rect){k.x + 25, k.y, k.w - (cross ? 47 : 31), k.h}, 0);
        ui_text(ui, (Rect){k.x + 25, k.y, k.w - 31, k.h}, T_BODY, valid ? th->text : th->danger, -1, name);
        dl_pop_clip(ui->d);
        if (!valid) snprintf(tip, sizeof tip, tr("“%s” is not a complete address. Double-click to change it."), who->email);
        else if (odd) snprintf(tip, sizeof tip, tr("Did you mean %s?"), better);
        else snprintf(tip, sizeof tip, "%s", who->email);
        ui_tooltip(ui, id, k, tip);
        ui_access(ui, id, k, "token", name, who->email);
        if (hit.pressed) {
            ui_focus(ui, in);
            if ((ui->mods & MOD_SHIFT) && t->sel_a >= 0) t->sel_b = i;
            else if (!sel) t->sel_a = t->sel_b = i;
        }
        if (hit.clicked && !(ui->mods & MOD_SHIFT)) t->sel_a = t->sel_b = i;
        if (hit.double_clicked) edit = i;
        if (hit.dragging && !ui_dragging(ui, "recipient")) {
            Dragged g = {c->num, f, sel ? lo : i, sel ? hi : i};
            ui_drag_begin(ui, "recipient", &g, sizeof g, name, g.b - g.a + 1);
        }
        if (hit.middle_clicked) gone = i;
        if (hit.right_clicked) {
            menu_at = i;
            t->sel_a = t->sel_b = i;
            ui_menu_open(ui, menu, ui->mx, ui->my);
        }
        if (cross) {
            Rect x_ = {k.x + k.w - 21, k.y + 3, 18, 20};
            Id xid = ui_id(ui, "token-x-%d-%d", f, i);
            if (ui_hit(ui, xid, x_).clicked) gone = i;
            dl_icon(ui->d, IC_CLOSE, x_.x + 2, x_.y + 3, 14, ui_hover(ui, xid, x_) ? th->text : th->text2);
        }
    }
    if (ui_menu_is_open(ui, menu) && menu_at < a->n) {
        const Addr *who = &a->v[menu_at];
        MenuItem m[12];
        int k = 0;
        char better[256];
        if (addr_better(who->email, better, sizeof better)) m[k++] = (MenuItem){.label = arena_printf(&ui->frame, tr("Change to %s"), better), .id = TK_BETTER, .icon = IC_CHECK};
        m[k++] = (MenuItem){.label = tr("Edit"), .id = TK_EDIT, .icon = IC_COMPOSE};
        m[k++] = (MenuItem){.label = tr("Copy address"), .id = TK_COPY, .icon = IC_COPY};
        if (ui == app.ui) m[k++] = (MenuItem){.label = tr("Show contact"), .id = TK_CARD, .icon = IC_PERSON};
        m[k++] = (MenuItem){0};
        static const char *const move[] = {"Move to To", "Move to Cc", "Move to Bcc"};
        if (f != FL_REPLY) for (int j = 0; j < 3; j++) if (j != f) m[k++] = (MenuItem){.label = tr(move[j]), .id = TK_MOVE + j};
        m[k++] = (MenuItem){0};
        m[k++] = (MenuItem){.label = tr("Remove"), .id = TK_REMOVE, .icon = IC_CLOSE};
        int got = ui_menu(ui, menu, m, k, false);
        if (got == TK_EDIT) edit = menu_at;
        else if (got == TK_COPY) copy_selected(c, f);
        else if (got == TK_REMOVE) gone = menu_at;
        else if (got == TK_CARD) contact_card_open(who->email, who->name, at[MIN(menu_at, shown - 1)]);
        else if (got == TK_BETTER) { free(a->v[menu_at].email); a->v[menu_at].email = xstrdup(better); compose_touch(c); }
        else if (got >= TK_MOVE) {
            addr_add(field_addrs(c, got - TK_MOVE), who->name, who->email);
            c->f[got - TK_MOVE].shown = true;
            gone = menu_at;
        }
    }
    if (gone >= 0) { addr_remove(a, gone); select_none(t); compose_touch(c); }
    if (edit >= 0) edit_token(c, ui, f, edit);
    if (*more) {
        if (ui_link(ui, ui_id(ui, "more-%d", f), x, r.y + y + LINE / 2 + 5, T_BODY, more)) ui_focus(ui, in);
        ui_focusable(ui, in, (Rect){x, r.y + y, 1, LINE});
        return h;
    }

    // What is being typed
    Hint hints[7];
    int nh = 0;
    if (focus) {
        if (t->in.n && !t->dismissed) nh = suggestions(c, t->in.p, hints, COUNT(hints));
        if (nh) {
            Addr plain[COUNT(hints)];
            for (int i = 0; i < nh; i++) plain[i] = hints[i].a;
            if (!t->moved || t->row >= nh) t->row = suggested(t->in.p, plain, nh), t->moved = false;
            bool down = ui_key(ui, KEY_DOWN, 0), up = !down && ui_key(ui, KEY_UP, 0);
            if (down) t->row = (t->row + 1) % nh;
            if (up) t->row = t->row > 0 ? t->row - 1 : nh - 1;
            t->moved |= down || up;
            if (t->row >= 0 && (ui_key(ui, KEY_ENTER, 0) || ui_key(ui, KEY_TAB, 0))) { take(c, f, &hints[t->row]); nh = 0; t->moved = false; }
        }
        token_keys(c, ui, f);
        if (ui_key(ui, KEY_TAB, 0)) { // to the next line that is written in, past the buttons; Shift+Tab goes to those
            int next = f == FL_TO ? FL_CC : f == FL_CC ? FL_BCC : f == FL_BCC ? FL_REPLY : FL_N;
            while (next < FL_N && !c->f[next].shown) next = next == FL_CC ? FL_BCC : next == FL_BCC ? FL_REPLY : FL_N;
            field_commit(c, f);
            if (next < FL_N) ui_focus(ui, input_id(c, next));
            else c->focus_next = 2;
        }
        if (t->in.n && (ui_key(ui, KEY_ENTER, 0))) field_commit(c, f);
        else if (!t->in.n && t->sel_b < 0 && ui_key(ui, KEY_ENTER, 0)) c->focus_next = 2;
    }
    Rect box = {x - 2, r.y + y + 2, MAX(right - x + 2, 60), LINE - 4};
    int got = ui_field(ui, in, box, &t->in, (FieldOpt){.borderless = true, .type = T_BODY});
    ui_access(ui, in, box, "text", tr(labels[f]), t->in.p);
    if (got & FIELD_ESC) c->esc = true;
    if (got & FIELD_CHANGED) {
        t->dismissed = t->moved = false;
        select_none(t);
        // A comma, a second address or a space after a whole one: it is finished
        int ats = 0;
        bool quoted = false, sep = false, named = false; // named: what stands before the < is a name, whatever it looks like
        for (const char *p = t->in.p; *p; p++) {
            if (*p == '"' && (p == t->in.p || p[-1] != '\\')) quoted = !quoted;
            if (*p == '<') named = true;
            ats += *p == '@' && !quoted;
            sep |= !quoted && (*p == ',' || *p == ';' || *p == '\n') && (ats || p[1] == 0 || strchr(p, '@') || *p != ',');
        }
        size_t len = t->in.n;
        bool done = false;
        if (len > 1 && t->in.p[len - 1] == ' ' && ats == 1 && !strchr(t->in.p, '<')) {
            char *s = xstrndup(t->in.p, len - 1);
            done = addr_valid(s);
            free(s);
        }
        if (sep || (ats > 1 && !named) || done) field_commit(c, f);
        c->touched = true;
    }
    bool here = ui_has_focus(ui, in);
    if (t->entered && !here) {
        field_commit(c, f);
        select_none(t);
        if (f != FL_TO && !a->n) t->shown = false; // an empty line for copies goes away when it is left
    }
    t->entered = here;
    suggest_view(c, ui, f, (Rect){x - 2, r.y + y, 4, LINE}, hints, focus ? nh : 0);
    return h;
}

// ── From ────────────────────────────────────────────────────────
float from_view(Composer *c, UI *ui, Rect r) {
    float label_w = label_width(c, ui);
    const Theme *t = ui->t;
    Identity *me = letter_identity(c);
    Id pop = comp_id(c, "from-list"), id = comp_id(c, "from");
    ui_text(ui, (Rect){r.x, r.y, label_w, LINE}, T_BODY, t->text2, -1, tr("From"));
    const bool nobody = letter_nobody(c);
    const char *name = me && me->name && !nobody ? me->name : "", *mail = nobody ? c->d.from ? c->d.from : tr("Choose a sender") : me && me->email ? me->email : tr("No account yet");
    if (nobody) me = NULL;
    TextStyle st = ui_type(ui, T_BODY);
    float nw = *name ? text_width_l(ui->d, st, name, -1) + 8 : 0;
    float w = MIN(nw + text_width_l(ui->d, st, mail, -1) + 36, r.w - label_w + 8);
    Rect b = {r.x + label_w - 8, r.y + 2, w, LINE - 4};
    Hit h = ui_hit(ui, id, b);
    if (h.hover || ui_popup_is_open(ui, pop)) dl_rect(ui->d, b, t->hover, 6);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, b, 6);
    ui_text(ui, (Rect){b.x + 8, b.y, MIN(nw, b.w - 32), b.h}, T_BODY, t->text, -1, name);
    if (b.w - 32 - nw > 20) ui_text(ui, (Rect){b.x + 8 + nw, b.y, b.w - 32 - nw, b.h}, T_BODY, nobody ? t->danger : t->text2, -1, mail);
    dl_icon(ui->d, IC_CHEVRON_DOWN, b.x + b.w - 22, b.y + 6, 16, t->text2);
    ui_access(ui, id, b, "button", tr("From"), mail);
    if (h.clicked) ui_popup_open(ui, pop, b);
    if (!ui_popup_is_open(ui, pop)) return LINE;

    int rows = 0, heads = 0;
    for (int i = 0; i < account_count(); i++) rows += account_at(i)->identities.n, heads += account_count() > 1;
    const char *at = me && me->email ? strchr(me->email, '@') : NULL;
    bool plus = at && !memchr(me->email, '+', (size_t)(at - me->email));
    const float lh = ui_line(ui, 18), each = 10 + 2 * lh;
    float list_h = MIN((float)rows * each + (float)heads * 26, 300);
    Rect body;
    if (!ui_popup_begin(ui, pop, 340, list_h + 12 + (plus ? 88 : 0), &body)) return LINE;
    Scroll sc = ui_scroll_begin(ui, comp_id(c, "from-scroll"), (Rect){body.x, body.y + 6, body.w, list_h}, (float)rows * each + (float)heads * 26);
    float y = body.y + 6 - *sc.offset;
    for (int i = 0; i < account_count(); i++) {
        Account *acc = account_at(i);
        if (heads) {
            dl_circle(ui->d, body.x + 20, y + 14, 4, acc->color | 0xFF000000);
            ui_text(ui, (Rect){body.x + 32, y, body.w - 44, 26}, T_SMALL, t->text2, -1, acc->name && *acc->name ? acc->name : acc->email);
            y += 26;
        }
        for (int k = 0; k < acc->identities.n; k++, y += each) {
            Identity *who = &acc->identities.v[k];
            Rect row = {body.x + 6, y, body.w - 12, each};
            Id rid = ui_id(ui, "from-%d-%d", i, k);
            Hit rh = ui_hit(ui, rid, row);
            if (rh.hover || ui_focus_visible(ui, rid)) dl_rect(ui->d, row, t->hover, 6);
            bool named = who->name && *who->name;
            ui_text(ui, (Rect){row.x + 10, row.y + (named ? 5 : each / 2 - 9), row.w - 46, named ? lh : 18}, T_BODY, t->text, -1, named ? who->name : who->email);
            if (named) ui_text(ui, (Rect){row.x + 10, row.y + 5 + lh, row.w - 46, lh}, T_SMALL, t->text2, -1, who->email);
            if (who == me) dl_icon(ui->d, IC_CHECK, row.x + row.w - 28, row.y + each / 2 - 9, 18, t->text);
            ui_access(ui, rid, row, "option", who->email, named ? who->name : NULL);
            if (rh.clicked) {
                compose_sender(c, acc->id, who->id ? who->id : "");
                ui_popup_close(ui, pop);
                c->focus_next = 3;
            }
        }
    }
    ui_scroll_end(ui, &sc);
    bool esc = false;
    if (plus) { // levan+shop@...: kept as an identity, since the server only sends from those it knows
        float py = body.y + 12 + list_h;
        dl_rect(ui->d, (Rect){body.x, py, body.w, 1}, t->line, 0);
        char head[200];
        snprintf(head, sizeof head, "%.*s+", (int)MIN(at - me->email, 60), me->email);
        ui_text(ui, (Rect){body.x + 16, py + 8, body.w - 32, 20}, T_SMALL, t->text2, -1, tr("An address of its own, for one purpose"));
        float hw = text_width_l(ui->d, st, head, -1), tail = text_width_l(ui->d, st, at, -1);
        Rect in = {body.x + 16 + hw + 6, py + 34, MAX(body.w - 32 - hw - tail - 76, 60), 32};
        ui_text(ui, (Rect){body.x + 16, in.y, hw + 2, 32}, T_BODY, t->text, -1, head);
        int got = ui_field(ui, comp_id(c, "plus"), in, &c->plus, (FieldOpt){.placeholder = tr("shop")});
        ui_text(ui, (Rect){in.x + in.w + 6, in.y, body.x + body.w - 74 - in.x - in.w, 32}, T_BODY, t->text, -1, at);
        esc = got & FIELD_ESC;
        bool good = c->plus.n > 0 && c->plus.n < 40;
        for (size_t i = 0; i < c->plus.n; i++) good &= strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-", c->plus.p[i]) != NULL;
        Rect use = {body.x + body.w - 62, in.y, 52, 32};
        if ((ui_button(ui, comp_id(c, "plus-use"), use, IC_NONE, tr("Use"), good ? 0 : BTN_DISABLED) || (got & FIELD_ENTER)) && good && account_count()) {
            char email[300];
            snprintf(email, sizeof email, "%s%s%s", head, c->plus.p, at);
            Account *acc = account_get(c->d.account);
            if (!acc) acc = account_at(0);
            Identity made = {.name = me->name, .email = email, .signature_html = me->signature_html};
            account_save_identity(acc->id, &made);
            for (int i = 0; i < acc->identities.n; i++) if (str_ieq(acc->identities.v[i].email, email)) {
                free(c->d.identity), free(c->d.from);
                c->d.identity = xstrdup(acc->identities.v[i].id ? acc->identities.v[i].id : ""), c->d.from = xstrdup(email);
            }
            letter_signature(c);
            letter_answers_to(c);
            c->plus.n = 0, c->plus.p[0] = 0;
            compose_touch(c);
            ui_popup_close(ui, pop);
            c->focus_next = 3;
        }
    }
    ui_popup_end(ui);
    if (esc || !account_count()) ui_popup_close(ui, pop); // or the last account was removed meanwhile
    return LINE;
}

// ── The stamp on the letter ─────────────────────────────────────
typedef struct { u64 who; double since; } Landing;
void recipient_stamp(Composer *c, UI *ui, Rect r) {
    const Theme *t = ui->t;
    const Addr *who[3];
    int n = 0;
    for (int f = 0; f < 3 && n < 3; f++) {
        const Addrs *a = field_addrs(c, f);
        for (int i = 0; i < a->n && n < 3; i++) if (addr_valid(a->v[i].email)) who[n++] = &a->v[i];
    }
    Landing *l = ui_state(ui, comp_id(c, "stamp"), sizeof *l);
    u64 now = n ? hash_str(who[0]->email) : 0;
    if (l->who != now) l->who = now, l->since = now ? ui->now : 0;
    if (!n) { // the place for it, as printed on an envelope
        Color line = with_alpha(t->text, t->dark ? .26f : .30f);
        float step = 6, dash = 3;
        for (int k = 0; k < 2; k++) {
            float y = k ? r.y + r.h - .5f : r.y + .5f, x = k ? r.x + r.w - .5f : r.x + .5f;
            for (float p = 1.5f; p < r.w - 1; p += step) dl_line(ui->d, r.x + p, y, r.x + MIN(p + dash, r.w), y, 1, line);
            for (float p = 1.5f; p < r.h - 1; p += step) dl_line(ui->d, x, r.y + p, x, r.y + MIN(p + dash, r.h), 1, line);
        }
        return;
    }
    float age = (float)(ui->now - l->since), z = ui->reduce_motion || age >= .16f ? 1 : ui_ease(age / .16f);
    if (z < 1) ui_repaint(ui);
    float cancel = c->sent_at > 0 ? ui_ease(CLAMP((float)((ui->now - c->sent_at) / .2), 0, 1)) : 0;
    for (int i = n - 1; i >= 0; i--) { // more people: their stamps look out behind the first
        Rect s = {r.x - (float)i * 9, r.y, r.w, r.h};
        char letters[12];
        addr_letters(who[i], letters);
        if (!i) { dl_push_alpha(ui->d, z); dl_push_zoom(ui->d, s.x + s.w / 2, s.y + s.h / 2, 1.18f - .18f * z); }
        dl_stamp(ui->d, s, who[i]->email, letters, i ? 0 : cancel, (i64)time(NULL), contact_photo(who[i]->email), t->dark);
        if (!i) { dl_pop_zoom(ui->d); dl_pop_alpha(ui->d); }
    }
    ui_access(ui, comp_id(c, "stamp"), r, "image", token_name(who[0]), who[0]->email);
}

// ── Sign and encrypt ────────────────────────────────────────────
bool has_key(const char *email) {
    KeyInfo k;
    return (pgp_find(email, &k) && k.encrypts && !k.expired) || smime_has(email, false);
}
// There would be a certificate for him, but its issuer has withdrawn it: then "has no key" would send one to ask for the wrong thing. NULL: that is not so
const char *key_withdrawn(const char *email) {
    static char text[768];
    char name[256], day[60];
    i64 when;
    if (!smime_withdrawn(email, name, &when)) return NULL;
    cert_show_day(day, when);
    snprintf(text, sizeof text, tr("Its issuer withdrew it on %s. Someone else may have its key and could read the letter. Ask for a new certificate, or turn Encrypt off."), day);
    return text;
}
bool can_encrypt(const Composer *c, const Addr **missing) {
    // One kind for all: a letter is either OpenPGP or S/MIME
    bool pgp = true, smime = true;
    const Addrs *all[] = {&c->d.to, &c->d.cc, &c->d.bcc};
    const Addr *none = NULL;
    for (int f = 0; f < 3; f++) for (int i = 0; i < all[f]->n; i++) {
        KeyInfo k;
        bool p = pgp_find(all[f]->v[i].email, &k) && k.encrypts && !k.expired, s = smime_has(all[f]->v[i].email, false);
        if (!p && !s && !none) none = &all[f]->v[i];
        pgp &= p, smime &= s;
    }
    if (missing) *missing = none;
    return pgp || smime;
}
static void to_keys(void *user UNUSED) { settings_open_at(PAGE_PRIVACY, "Add a key you have"); }
void keys_view(Composer *c, UI *ui) {
    Id pop = comp_id(c, "keys");
    if (!ui_popup_is_open(ui, pop)) { c->keys_said = 0; return; }
    const Theme *t = ui->t;
    Identity *me = letter_identity(c);
    KeyInfo k = {0};
    bool mine = me && ((pgp_find(me->email, &k) && k.secret) || smime_has(me->email, true));
    const Addr *missing;
    bool all = can_encrypt(c, &missing);
    int n = recipients(c), shown = MIN(n, 6);
    bool theirs = !all && n && c->advice >= AC_DOUBTFUL; // keys that came with their letters
    Rect b;
    // Said here, before the switch is touched: afterwards it comes too late for this letter. Once open it is there or not:
    // the switch must not move away from under the pointer
    if (!c->keys_said) { // their key came with a letter, and it is one's own that is lacking: "someone has no key" would send one to ask the wrong person
        AutocryptPeer p;
        c->keys_mine = !mine && missing && pgp_autocrypt_peer(missing->email, &p);
        if (mine && missing && c->advice == AC_NONE) c->advice_for = 0, advice_ask(c); // one's own key may have been made since it was asked
    }
    if (!c->keys_said) c->keys_said = !c->d.encrypt && (all || theirs) && was_out(c) ? 2 : 1;
    const char *before = c->keys_said == 2 ? tr("What is saved already was not encrypted, and may stay with your mail provider for a while. A secret is safer in a new letter, with Encrypt on from the start.") : NULL;
    const char *hints[2] = {mine ? tr("They can see that it comes from you") : tr("You need a key first"),
                            all || !n ? tr("The subject is not encrypted") : c->keys_mine ? tr("You need a key first") : theirs ? tr("Their keys came by mail and were not checked")
                            : missing ? key_withdrawn(missing->email) ? tr("Not possible: a certificate was withdrawn") : tr("Not possible yet: someone has no key") : tr("Not possible: some use OpenPGP, others S/MIME")};
    const char *make = mine || c->d.sign ? NULL : tr("Create a key"); // where the switch could do nothing
    const float beside[2] = {make ? ui_button_width(ui, IC_NONE, make, BTN_SMALL) + 12 : 52, 52};
    float pw = 320; // more where the words are longer
    for (int i = 0; i < 2; i++) pw = CLAMP(ceilf(text_width_l(ui->d, ui_type(ui, T_SMALL), hints[i], -1)) + 32 + beside[i] + 4, pw, MIN(420 * MAX(1, ui->text_scale), ui->w - 32));
    float bh = before ? dl_paragraph(NULL, ui_type(ui, T_SMALL), rect(0, 0, pw - 32 - 24, 0), 18, 6, 0, before, -1) + 12 : 0;
    const float l1 = ui_line(ui, 20), l2 = ui_line(ui, 18), rh = 8 + l1 + l2, both = 10 + 2 * (rh + 4) + 6;
    if (!ui_popup_begin(ui, pop, pw, both + bh + (n ? 13 + (float)shown * 32 + (n > shown ? 24 : 0) + 6 : 0), &b)) return;
    for (int i = 0; i < 2; i++) {
        Rect r = {b.x + 16, b.y + 10 + (float)i * (rh + 4), b.w - 32, rh};
        bool *on = i ? &c->d.encrypt : &c->d.sign;
        const char *title = i ? tr("Encrypt") : tr("Sign");
        ui_text(ui, (Rect){r.x, r.y + 3, r.w - beside[i], l1}, T_BODY_MED, t->text, -1, title);
        ui_text(ui, (Rect){r.x, r.y + 3 + l1, r.w - beside[i], l2}, T_SMALL, t->text2, -1, hints[i]);
        ui_access(ui, ui_id(ui, i ? "encrypt-hint" : "sign-hint"), (Rect){r.x, r.y + 3 + l1, r.w - beside[i], l2}, "label", hints[i], NULL);
        if (!i && make) {
            if (ui_button(ui, comp_id(c, "make-key"), (Rect){r.x + r.w - beside[0] + 12, r.y + 9, beside[0] - 12, 28}, IC_NONE, make, BTN_SMALL)) settings_open_at(PAGE_PRIVACY, "Create a key");
            continue;
        }
        bool v = *on;
        if (ui_toggle(ui, ui_id(ui, i ? "encrypt" : "sign"), (Rect){r.x + r.w - 40, r.y + 11, 40, 24}, &v)) {
            if (i && v && theirs) advice_take(c);
            else if (i && !v) { encrypt_off(c); if (c->off_ask) ui_popup_close(ui, pop); }
            else if (i && all) encrypt_set(c, true);
            else if (!i && (mine || !v)) *on = v;
            else if (!i || (v && c->keys_mine)) settings_open_at(PAGE_PRIVACY, "Create a key");
            else if (v && missing && key_withdrawn(missing->email)) ui_toast(ui, arena_printf(&ui->frame, tr("%s: the certificate was withdrawn"), person_name(missing->email, missing->name)), NULL, NULL, NULL);
            else if (v && missing) ui_toast(ui, tr("With OpenPGP only the two of you can read a letter. You need the public key of the other person, and they need yours."), tr("Settings"), to_keys, NULL); // a switch that only springs back says nothing
            if (i && before) c->said_before = false; // just read here
            compose_touch(c);
        }
        ui_access(ui, ui_id(ui, i ? "encrypt" : "sign"), (Rect){r.x + r.w - 40, r.y + 11, 40, 24}, "switch", title, *on ? "on" : "off");
    }
    if (before) {
        Rect r = {b.x + 16 + 24, b.y + both - 6, b.w - 32 - 24, bh - 12};
        dl_icon(ui->d, IC_INFO, b.x + 16, r.y + 1, 16, t->text2);
        dl_paragraph(ui->d, ui_type(ui, T_SMALL), r, 18, 6, t->text2, before, -1);
        ui_access(ui, comp_id(c, "keys-before"), r, "label", before, NULL);
    }
    if (n) {
        float y = b.y + both + bh;
        dl_rect(ui->d, (Rect){b.x, y, b.w, 1}, t->line, 0);
        y += 7;
        const Addrs *lists[] = {&c->d.to, &c->d.cc, &c->d.bcc};
        int k_ = 0;
        for (int f = 0; f < 3; f++) for (int i = 0; i < lists[f]->n && k_ < shown; i++, k_++) {
            const Addr *who = &lists[f]->v[i];
            bool has = theirs || has_key(who->email) || (c->keys_mine && missing && str_ieq(who->email, missing->email));
            small_stamp(ui, (Rect){b.x + 16, y + 7, 15, 18}, who);
            const char *state = has ? tr("Has a key") : key_withdrawn(who->email) ? tr("Certificate withdrawn") : tr("No key");
            const float kw = ceilf(text_width_l(ui->d, ui_type(ui, T_SMALL), state, -1)) + 2;
            ui_text(ui, (Rect){b.x + 40, y, b.w - 56 - kw, 32}, T_BODY, t->text, -1, token_name(who));
            ui_text(ui, (Rect){b.x + b.w - 16 - kw, y, kw, 32}, T_SMALL, has ? t->text2 : t->warn, 1, state);
            y += 32;
        }
        if (n > shown) ui_textf(ui, (Rect){b.x + 16, y, b.w - 32, 20}, T_SMALL, t->text2, -1, tr("and %d more"), n - shown);
    }
    ui_popup_end(ui);
}
