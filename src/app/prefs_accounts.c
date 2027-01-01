// Accounts: how they are doing, their names and colours, identities and
// signatures, and adding or removing one.
#include "app/prefs.h"
#include "app/compose.h"
#include "base/loop.h"

static struct {
    int account;           // the one whose page is open, 0: the list
    int shown;             // whose name is in the field
    Buf name;
    // The identity being edited
    bool identity_open;
    char *identity;        // its id, NULL: a new one
    Buf id_name, id_email;
    Editor *sig;
    bool dirty, bad_email;
    double changed;
    int timer;
    bool ask_remove, ask_forget;
    double checking;       // when the check began
} ac;

int pref_own_count(void) {
    int n = 0;
    for (int i = 0; i < account_count(); i++) n += !account_at(i)->parent;
    return n;
}
Account *pref_own_at(int k) {
    for (int i = 0; i < account_count(); i++) if (!account_at(i)->parent && !k--) return account_at(i);
    return NULL;
}
static const char *shared_by(const Account *a) { return arena_printf(&app.ui->frame, tr("Shared by %s"), sharer_name(a)); }
static void set(Buf *b, const char *s) {
    b->n = 0;
    if (b->p) b->p[0] = 0;
    if (s) buf_str(b, s);
}
static const char *text(const Buf *b) { return b->p ? b->p : ""; }

// ── Identities ──────────────────────────────────────────────────
static void identity_write(void) {
    if (ac.timer) loop_cancel(ac.timer);
    ac.timer = 0;
    if (!ac.dirty || !ac.identity_open) return;
    Account *a = account_get(ac.account);
    if (!a || !addr_valid(text(&ac.id_email))) return; // stays dirty, the page says why
    Buf html = {0};
    if (!editor_empty(ac.sig)) editor_html(ac.sig, &html);
    if (cfg.photo_place) photo_places_in_text(&html); // a signature goes to the server, and into every letter
    Identity i = {.id = ac.identity, .name = (char *)text(&ac.id_name), .email = (char *)text(&ac.id_email), .signature_html = html.p};
    Identity *old = NULL;
    for (int k = 0; k < a->identities.n; k++) if (ac.identity && str_eq(a->identities.v[k].id, ac.identity)) old = &a->identities.v[k];
    if (old) { i.reply_to = old->reply_to; i.bcc = old->bcc; }
    int before = a->identities.n;
    account_save_identity(a->id, &i);
    ac.dirty = false;
    a = account_get(ac.account);
    if (!ac.identity && a && a->identities.n > before) {
        free(ac.identity);
        ac.identity = xstrdup(a->identities.v[a->identities.n - 1].id);
    }
    buf_free(&html);
}
static void on_timer(void *user) { (void)user; ac.timer = 0; identity_write(); }
static void identity_touch(void) {
    ac.dirty = true;
    if (ac.timer) loop_cancel(ac.timer);
    ac.timer = loop_timer(.8, on_timer, NULL);
}
// Without a whole address an identity cannot be saved. What was written on it is kept, and is there when the page is opened again
static struct { int account; char *identity; Buf name, email; Editor *sig; } unsaved;
static const char *own_name(const Account *a) { return a->identities.n ? a->identities.v[0].name : NULL; } // the name of the account is for its owner only
static void identity_open(const Account *a, const Identity *i);
static void unsaved_open(void *user) {
    (void)user;
    if (!unsaved.sig || !account_get(unsaved.account)) return;
    settings_open(PAGE_ACCOUNTS); // an identity that is open there is saved first
    const Account *a = account_get(ac.account = unsaved.account);
    const Identity *of = NULL;
    for (int k = 0; k < a->identities.n; k++) if (unsaved.identity && str_eq(a->identities.v[k].id, unsaved.identity)) of = &a->identities.v[k];
    if (of || !unsaved.identity) identity_open(a, of);
}
static void unsaved_drop(void) {
    if (unsaved.sig) editor_free(unsaved.sig);
    unsaved.sig = NULL;
    free(unsaved.identity);
    unsaved.identity = NULL;
    if (app.ui) ui_toast_drop(app.ui, unsaved_open);
}
static bool worth_keeping(const Account *a) { // more than an empty form
    const char *given = own_name(a) ? own_name(a) : "";
    return ac.identity || ac.id_email.n || !editor_empty(ac.sig) || !str_eq(text(&ac.id_name), given);
}
bool identity_unfinished(void) {
    const Account *a = ac.dirty && ac.identity_open ? account_get(ac.account) : NULL;
    return (unsaved.sig && account_get(unsaved.account)) || (a && !addr_valid(text(&ac.id_email)) && worth_keeping(a));
}
void identity_unfinished_show(void) { if (unsaved.sig && !app.settings_open) unsaved_open(NULL); }
static void identity_close(void) {
    identity_write();
    const Account *a = ac.dirty && ac.identity_open ? account_get(ac.account) : NULL;
    if (a && worth_keeping(a)) {
        unsaved_drop();
        unsaved.account = a->id, unsaved.identity = ac.identity, unsaved.sig = ac.sig;
        set(&unsaved.name, text(&ac.id_name));
        set(&unsaved.email, text(&ac.id_email));
        ac.sig = NULL, ac.identity = NULL;
        if (app.ui) ui_toast_for(app.ui, tr("The identity was not saved, because its address is not complete."), tr("Edit"), 12, unsaved_open, NULL);
    }
    if (ac.sig) editor_free(ac.sig);
    ac.sig = NULL;
    free(ac.identity);
    ac.identity = NULL;
    ac.identity_open = ac.dirty = ac.bad_email = false;
}
static void identity_open(const Account *a, const Identity *i) {
    identity_close();
    ac.identity_open = true;
    ac.identity = i && i->id ? xstrdup(i->id) : NULL;
    if (unsaved.sig && unsaved.account == a->id && str_eq(unsaved.identity ? unsaved.identity : "", ac.identity ? ac.identity : "")) {
        set(&ac.id_name, text(&unsaved.name));
        set(&ac.id_email, text(&unsaved.email));
        ac.sig = unsaved.sig, unsaved.sig = NULL;
        ac.dirty = ac.bad_email = true;
        unsaved_drop();
        return;
    }
    set(&ac.id_name, i ? i->name : own_name(a));
    set(&ac.id_email, i ? i->email : "");
    ac.sig = editor_new(true);
    if (i && i->signature_html) editor_set_html(ac.sig, i->signature_html, (int)strlen(i->signature_html));
}
void accounts_leave(void) {
    identity_close();
    ac.account = ac.shown = 0;
}
static void identity_page(Account *a) {
    UI *ui = app.ui;
    if (pref_back(ac.identity ? text(&ac.id_email) : tr("New identity"))) { identity_close(); return; }
    float w = MIN(320, pf.w);
    pf.first = true;
    if (pref_text("Name", "What people see when you write to them.", NULL, &ac.id_name, "Your name", w) & FIELD_CHANGED) identity_touch();
    int f = pref_text("Address", NULL, NULL, &ac.id_email, "name@example.com", w);
    if (f & FIELD_CHANGED) { identity_touch(); ac.bad_email = false; }
    if (f & (FIELD_BLUR | FIELD_ENTER)) ac.bad_email = !addr_valid(text(&ac.id_email));
    if (ac.bad_email) { pref_para(pf.x, pf.w, T_SMALL, ui->t->danger, tr("An address looks like this: name@example.com.")); pf.y += 8; }
    pref_section("Signature", "Goes under every letter you write as this identity.");
    pf.y += 4;
    if (pref_rich(ID("signature"), ac.sig, 120, "Signature", "For example your name, your work and a phone number")) identity_touch();
    pref_gap(20);
    if (ac.identity && a->identities.n > 1) {
        const char *s = tr("Delete this identity");
        if (ui_button(ui, ID("identity-delete"), rect(pf.x, pf.y, ui_button_width(ui, IC_TRASH, s, BTN_DANGER), 32), IC_TRASH, s, BTN_DANGER)) ac.ask_forget = true;
        pf.y += 40;
        if (ui_confirm(ui, ID("identity-ask"), &ac.ask_forget, tr("Delete this identity?"), tr("Its signature goes with it. Letters you sent stay."), tr("Delete"), true) == 1) {
            char *id = xstrdup(ac.identity);
            ac.dirty = false;
            identity_close();
            account_delete_identity(a->id, id);
            free(id);
        }
    }
}

// ── How an account is doing ─────────────────────────────────────
static const char *state_text(const Account *a, Color *c) {
    const Theme *t = app.ui->t;
    *c = t->text2;
    if (a->demo) return tr("Demo account; nothing leaves this computer");
    switch (a->state) {
    case ACC_OK:
        if (a->sync < 1) return arena_printf(&app.ui->frame, tr("Fetching your mail, %d%%"), (int)(a->sync * 100));
        *c = t->ok;
        return tr("Connected");
    case ACC_CONNECTING: return tr("Connecting");
    case ACC_OFFLINE: *c = t->warn; return tr("Offline. It will connect again by itself");
    case ACC_AUTH: *c = t->danger; return mail_key_file() ? tr("The file with the passwords does not open") : a->error && *a->error ? a->error : tr("The server did not accept the password");
    case ACC_ERROR: *c = t->danger; return a->error && *a->error ? a->error : tr("The connection does not work");
    }
    return "";
}
static void quota(const Account *a) {
    UI *ui = app.ui;
    if (!a->quota_total) return;
    char used[32], total[32];
    size_text(used, sizeof used, a->quota_used);
    size_text(total, sizeof total, a->quota_total);
    float v = (float)((double)a->quota_used / (double)a->quota_total);
    const char *line = arena_printf(&ui->frame, tr("%s of %s used"), used, total);
    Rect c;
    pref_section("Storage", NULL);
    if (pref_row_as(NAMED, line, v > .9f ? tr("Almost full. New mail is turned away when nothing is left; empty the trash or delete large letters.") : NULL, "quota space full", MIN(240, pf.w * .4f), &c)) {
        Rect b = rect(c.x, c.y + 13, c.w, 6);
        dl_rect(ui->d, b, ui->t->press, 3);
        dl_rect(ui->d, rect(b.x, b.y, MAX(6, b.w * MIN(v, 1)), 6), v > .9f ? ui->t->danger : ui->t->text2, 3);
        ui_access(ui, ID("quota"), b, "progress", tr("Storage"), line);
    }
}
static void shared_page(Account *a) {
    UI *ui = app.ui;
    if (pref_back(shared_by(a))) { ac.account = 0; return; }
    Account *home = account_get(a->parent);
    pref_note(a->readonly ? "Someone else shares this with you. You can read it, but change nothing." : "Someone else shares this with you. What you change is changed for them too.");
    pf.first = true;
    Rect r;
    if (home) pref_row_as(NAMED, tr("Comes with"), home->email, NULL, 0, NULL);
    if (pref_row("Colour", NULL, NULL, 248, &r)) {
        u32 color = a->color;
        if (pref_swatches(ID("account-colour"), r.x, r.y + 4, &color)) account_set(a->id, a->name, color);
    }
    bool on = !notify_silenced(a->id, 0);
    if (pref_toggle("Notify about new mail here", NULL, NULL, &on)) notify_silence(a->id, 0, !on);
    if (pref_button("Hide it", "It comes back when you remove your account and add it again.", NULL, IC_EYE_OFF, "Hide", BTN_DANGER)) ac.ask_remove = true;
    if (ui_confirm(ui, ID("hide"), &ac.ask_remove, arena_printf(&ui->frame, tr("Hide what %s shares?"), a->name && *a->name ? a->name : a->email), tr("Nothing is deleted, neither here nor there."), tr("Hide"), true) == 1) {
        int id = a->id;
        ac.dirty = false;
        accounts_leave();
        account_remove(id);
    }
}
const char *account_lost(int id) { // (446)
    UI *ui = app.ui;
    int letters = 0, changes = 0, later = 0, *open = arena_alloc(&ui->frame, (size_t)(app.composers.n + 1) * sizeof(int));
    for (int i = 0; i < app.composers.n; i++) open[i] = app.composers.v[i]->d.draft_email; // these stay open, unless everything goes
    for (int i = 0; i < account_count(); i++) {
        const Account *a = account_at(i);
        if (id ? a->id == id : !a->parent) letters += account_unsent(a->id, open, id ? app.composers.n : 0), changes += account_waiting(a->id), later += account_held(a->id);
    }
    const char *one = !letters ? "" : letters == 1 ? tr("1 letter has not been sent yet and will be lost.") : arena_printf(&ui->frame, tr("%d letters have not been sent yet and will be lost."), letters);
    const char *file = (id ? exports_from(id) : exports_busy()) ? tr("The export is not finished. What was written so far will be thrown away.") : "";
    if (*file) one = *one ? arena_printf(&ui->frame, "%s %s", one, file) : file;
    const char *two = !changes ? "" : changes == 1 ? tr("1 change is not on the server yet and will be lost.") : arena_printf(&ui->frame, tr("%d changes are not on the server yet and will be lost."), changes);
    if (*two) one = *one ? arena_printf(&ui->frame, "%s %s", one, two) : two;
    if (!later) return one;
    two = later == 1 ? tr("1 scheduled letter is on the server and will still be sent at its time. If you do not want that, take it back first.")
        : arena_printf(&ui->frame, tr("%d scheduled letters are on the server and will still be sent at their time. If you do not want that, take them back first."), later);
    return *one ? arena_printf(&ui->frame, "%s %s", one, two) : two;
}
static void account_page(Account *a) {
    UI *ui = app.ui;
    if (a->parent) { shared_page(a); return; }
    if (ac.identity_open) { identity_page(a); return; }
    if (ac.shown != a->id) { ac.shown = a->id; set(&ac.name, a->name); }
    if (pref_back(a->email)) { ac.account = ac.shown = 0; return; }
    Color c;
    const char *state = state_text(a, &c);
    Rect r;
    pf.first = true;
    bool checking = ac.checking > 0 && now_s() - ac.checking < 15 && (now_s() - ac.checking < 1 || a->state == ACC_CONNECTING);
    if (!checking) ac.checking = 0;
    const char *check = tr("Check the connection");
    float bw = ui_button_width(ui, IC_REFRESH, check, 0);
    if (pref_row_as(NAMED, checking ? tr("Checking the connection") : state, a->error && a->state != ACC_ERROR && *a->error ? a->error : NULL, "state error server", a->demo ? 0 : bw, &r)) {
        if (checking) { ui_spinner(ui, r.x + r.w - 16, r.y + 16, 8, ui->t->text2); ui_repaint_in(ui, .3); }
        else if (!a->demo && ui_button(ui, ID("check"), r, IC_REFRESH, check, 0)) { ac.checking = now_s(); mail_sync_now(); }
    }
    if (a->state == ACC_AUTH) {
        if (pref_button("Sign in again", a->oauth ? "The server wants to know once more that it is you." : "The password was changed, or an app password was withdrawn.", NULL, IC_KEY, "Sign in", BTN_PRIMARY)) setup_again(a->id);
    }
    if (a->unsaved && pref_button("The password is not saved", a->unsaved, NULL, IC_KEY, "Try again", 0)) setup_again(a->id);
    int f = pref_text("Name", "For you only, to tell your accounts apart.", NULL, &ac.name, NULL, MIN(280, pf.w));
    if (f & FIELD_CHANGED && ac.name.n) account_set(a->id, text(&ac.name), a->color);
    if (pref_row("Colour", NULL, NULL, 248, &r)) {
        u32 color = a->color;
        if (pref_swatches(ID("account-colour"), r.x, r.y + 4, &color)) account_set(a->id, a->name, color);
    }
    quota(a);
    pref_section("Identities", "The names and addresses you write as. Each has its own signature.");
    for (int i = 0; i < a->identities.n; i++) {
        Identity *id = &a->identities.v[i];
        const char *hint = id->signature_html && *id->signature_html ? tr("Has a signature") : tr("No signature yet");
        const char *label = id->name && *id->name ? arena_printf(&ui->frame, "%s <%s>", id->name, id->email) : id->email;
        const char *edit = tr("Edit");
        ui_push_id(ui, ID("identity-%s", id->id ? id->id : ""));
        if (pref_row_as(NAMED, label, hint, NULL, ui_button_width(ui, IC_NONE, edit, 0), &r) && ui_button(ui, ID("edit"), r, IC_NONE, edit, 0)) identity_open(a, id);
        ui_pop_id(ui);
        if (ac.identity_open) return;
    }
    pref_gap(8);
    const char *add = tr("Add an identity");
    if (ui_button(ui, ID("identity-add"), rect(pf.x, pf.y, ui_button_width(ui, IC_PLUS, add, 0), 32), IC_PLUS, add, 0)) identity_open(a, NULL);
    pref_gap(72);
    pf.first = true;
    if (pref_button("Remove this account from Fosta", "Its mail stays on the server.", "delete", IC_LOGOUT, "Remove", BTN_DANGER)) ac.ask_remove = true;
    const char *q = arena_printf(&ui->frame, tr("Remove %s?"), a->email);
    const char *what = tr("The copy of its mail and its password are deleted from this computer. Mail on the server stays.");
    const char *lost = ac.ask_remove ? account_lost(a->id) : "";
    if (*lost) what = arena_printf(&ui->frame, "%s %s", lost, what);
    if (ui_confirm_ex(ui, ID("remove"), &ac.ask_remove, q, what, tr("Remove"), *lost ? tr("Keep the account") : NULL, true) == 1) {
        int id = a->id;
        ac.dirty = false;
        accounts_leave();
        account_remove(id);
        sent_check(), closed_check();
        if (!account_count()) { app.settings_open = false; app.setup_open = true; }
    }
}

void page_accounts(void) {
    UI *ui = app.ui;
    if (pref_searching()) {
        for (int i = 0; i < account_count(); i++) {
            Account *a = account_at(i);
            if (pref_button_as(NAMED, a->email, NULL, "identity signature colour remove quota storage password name", IC_NONE, "Open", 0)) {
                settings_open(PAGE_ACCOUNTS);
                ac.account = a->id;
            }
        }
        if (pref_button("Add an account", NULL, "new sign in login setup", IC_PLUS, "Add", 0)) setup_dialog();
        import_row();
        if (!app.demo) keeping_section();
        return;
    }
    Account *open = ac.account ? account_get(ac.account) : NULL;
    if (open) { account_page(open); return; }
    ac.account = 0;
    const float rh = 72;
    int order[64], n = 0;
    for (int i = 0; i < pref_own_count() && n < 64; i++) {
        order[n++] = pref_own_at(i)->id;
        for (int k = 0; k < account_count() && n < 64; k++) if (account_at(k)->parent == pref_own_at(i)->id) order[n++] = account_at(k)->id;
    }
    for (int i = 0; i < n; i++) {
        Account *a = account_get(order[i]);
        if (!a) continue;
        Rect r = pref_block(rh);
        if (a->parent) cut_left(&r, 56);
        Id id = ID("account-%d", a->id);
        Hit h = ui_hit(ui, id, r);
        if (h.hover) { dl_rect(ui->d, inset(r, -12, 0), ui->t->hover, 6); ui_cursor(ui, CUR_POINTER); }
        else if (i) ui_separator(ui, rect(r.x, r.y, r.w, 1));
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(r, -12, 0), 6);
        Addr me = {a->identities.n ? a->identities.v[0].name : a->name, a->email}; // the stamp that others see
        stamp_view(rect(r.x, r.y + 12, 40, 48), &me, 0, 0);
        Color c;
        const char *state = state_text(a, &c), *title = a->parent ? shared_by(a) : a->email;
        float lh = pref_line(T_BODY), top = r.y + (rh - lh - pref_line(T_SMALL) - 2) / 2;
        ui_text(ui, rect(r.x + 56, top, r.w - 90, lh), T_BODY_MED, ui->t->text, -1, title);
        dl_circle(ui->d, r.x + 60, top + lh + 2 + pref_line(T_SMALL) / 2, 3, c);
        ui_text(ui, rect(r.x + 70, top + lh + 2, r.w - 110, pref_line(T_SMALL)), T_SMALL, ui->t->text2, -1, state);
        dl_icon(ui->d, IC_CHEVRON_RIGHT, r.x + r.w - 20, r.y + rh / 2 - 9, 18, ui->t->text3);
        ui_access(ui, id, r, "button", title, state);
        if (h.clicked) ac.account = a->id;
    }
    pref_gap(16);
    const char *add = tr("Add an account");
    if (ui_button(ui, ID("account-add"), rect(pf.x, pf.y, ui_button_width(ui, IC_PLUS, add, 0), 32), IC_PLUS, add, 0)) setup_dialog();
    pf.y += 32;
    pref_gap(40);
    pf.first = true;
    import_row();
    if (!app.demo) keeping_section();
}
