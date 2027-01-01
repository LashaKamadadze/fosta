// The left column: writing, mailboxes, labels, searches, and the way to the
// calendar and the contacts.
#include "app/shell.h"
#include <math.h>

#define ITEM_H 32.0f
#define MIME_BOX "mailbox" // a mailbox being dragged inside the sidebar

typedef enum { IT_BOX, IT_LABEL, IT_SAVED, IT_HEAD, IT_ACCOUNT, IT_NEW_BOX, IT_NEW_LABEL } Kind;
typedef struct {
    Kind kind;
    int id, depth, count, account;
    const char *label;
    Icon icon;
    Color color;      // of the icon or dot, 0: as text
    bool parent, closed, add, gap;
    int trouble;      // a letter in it: 1 may have arrived, nobody can tell; 2 could not be sent
    const char *why;  // the same in words
    bool ours;        // a mailbox in its place in the tree: before and after it others can be put
    const char *key;  // of a heading: what remembers whether it is closed
} Item;
static Vec(Item) items;

static struct {
    Kind kind;        // what is being named
    int id, account, parent;
    bool on, fresh;
    Buf text;
} edit;
static struct { Kind kind; int id; } menu;
static struct { Kind kind; int id; double since; } hold; // a drag resting on a closed mailbox opens it

static const u32 inks[] = {0xC8385A, 0x2C5F93, 0x23806B, 0xB9791F, 0x7B4A8E, 0x50677F, 0xA94F35, 0x5E7A32};
static const char *const ink_names[] = {"Carmine", "Prussian blue", "Viridian", "Ochre", "Plum", "Slate", "Brick", "Moss"};
// The inks are made for stamps; as small signs on the dark ground they need more light
Color ink_shown(u32 c) { return mix(c | 0xFF000000, 0xFFFFFFFF, app.ui->t->dark ? .3f : 0); }

// ── What is listed ──────────────────────────────────────────────
// What is done with one line may replace mailboxes and labels while the others are still to be drawn: so no line
// points into the model, each has a copy of its name
static void own_names(void) {
    for (int i = 0; i < items.n; i++) {
        Item *it = &items.v[i];
        if (it->label) it->label = arena_strndup(&app.ui->frame, it->label, strlen(it->label));
    }
}
static bool head_closed(const char *key) { return str_eq(setting_get(key), "closed"); }

static void add_children(int account, int parent, int depth) {
    if (depth > 8) return;
    for (int i = 0; i < box_count(); i++) {
        Mailbox *b = box_at(i);
        if (b->account != account || b->role != ROLE_NONE || b->id == parent) continue;
        Mailbox *up = b->parent ? box_get(b->parent) : NULL;
        int under = up && up->role == ROLE_NONE ? up->id : 0; // children of the inbox stand at the top level
        if (under != parent) continue;
        bool has = false;
        for (int k = 0; k < box_count() && !has; k++) has = box_at(k)->parent == b->id && box_at(k)->role == ROLE_NONE;
        vec_push(&items, ((Item){.kind = IT_BOX, .id = b->id, .depth = depth, .count = b->unread, .account = account, .label = b->name,
                                 .icon = IC_FOLDER, .color = b->color ? ink_shown(b->color) : 0, .parent = has, .closed = b->collapsed, .ours = true}));
        if (has && !b->collapsed) add_children(account, b->id, depth + 1);
        if (edit.on && edit.kind == IT_NEW_BOX && edit.parent == b->id) vec_push(&items, ((Item){.kind = IT_NEW_BOX, .depth = depth + 1, .icon = IC_FOLDER}));
    }
}
static void add_smart(int id) {
    vec_push(&items, ((Item){.kind = IT_BOX, .id = id, .label = box_title(id), .icon = box_icon(id), .count = id == SMART_ALL_INBOXES || id == SMART_UNREAD ? smart_unread(id) : 0}));
}
// How many rows the list has there: a conversation counts once, as it does in the list
static int rows_in(const Mailbox *b) {
    static struct { int box, n; } known[24];
    static int n_known;
    static u64 version;
    static bool threads;
    if (version != mail_version() || threads != cfg.threads) version = mail_version(), threads = cfg.threads, n_known = 0;
    for (int i = 0; i < n_known; i++) if (known[i].box == b->id) return known[i].n;
    Query q = {.box = b->id, .threads = cfg.threads};
    List l = mail_list(&q);
    int n = l.more ? b->total : l.n;
    mail_list(&app.query); // the one that is showing stays the one that was asked for last
    if (n_known < COUNT(known)) known[n_known].box = b->id, known[n_known++].n = n;
    return n;
}
static bool lies_in(const Email *e, int box) { for (int i = 0; i < e->boxes.n; i++) if (e->boxes.v[i] == box) return true; return false; }
static bool any_planned(int box) { // the server counts only what it has: without a connection the letters sent later are known here alone
    for (int i = 0; i < outbox_count(); i++) {
        OutItem o = outbox_at(i);
        const Email *e = o.state == 3 ? email_get(o.email) : NULL;
        if (e && lies_in(e, box)) return true;
    }
    return false;
}
static OutItem any_stuck(const Mailbox *b) { // refused, or lost on the way: that must not be seen only by whoever looks into Sent, or into Scheduled where it lies there
    OutItem worst = {0};
    const Mailbox *later = NULL;
    for (int i = 0; i < box_count() && !later; i++) if (box_at(i)->account == b->account && box_at(i)->role == ROLE_SCHEDULED) later = box_at(i);
    for (int i = 0; i < outbox_count() && (b->role == ROLE_SENT || b->role == ROLE_SCHEDULED); i++) {
        OutItem o = outbox_at(i);
        const Email *e = o.state == 2 ? email_get(o.email) : NULL;
        if (!e || e->account != b->account || (later && lies_in(e, later->id)) != (b->role == ROLE_SCHEDULED)) continue;
        if (!worst.id || (worst.doubt && !o.doubt)) worst = o;
    }
    return worst;
}
static void add_role(Mailbox *b) {
    const OutItem stuck = any_stuck(b);
    bool any = b->total || (b->role == ROLE_SCHEDULED && (any_planned(b->id) || stuck.id));
    int count = b->role == ROLE_INBOX ? b->unread : b->role == ROLE_DRAFTS || b->role == ROLE_SCHEDULED || b->role == ROLE_SNOOZED ? any ? rows_in(b) : 0 : 0;
    if ((b->role == ROLE_SCHEDULED || b->role == ROLE_TEMPLATES) && !any) return; // shown once there is something in it
    vec_push(&items, ((Item){.kind = IT_BOX, .id = b->id, .label = box_title(b->id), .icon = role_icon(b->role), .count = count, .account = b->account, .trouble = !stuck.id ? 0 : stuck.doubt ? 1 : 2, .why = stuck.id ? letter_stuck(&stuck) : NULL,
                             .color = b->color ? ink_shown(b->color) : 0}));
}
static bool add_head(const char *label, const char *key, bool add, int account) {
    bool closed = head_closed(key);
    vec_push(&items, ((Item){.kind = IT_HEAD, .label = label, .key = key, .closed = closed, .add = add, .account = account, .gap = true}));
    return !closed;
}
static void add_first(const char *label, const char *key, int account, bool gap) { // instead of a heading with nothing under it: the line that makes the first one
    vec_push(&items, ((Item){.kind = IT_HEAD, .label = label, .key = key, .icon = IC_PLUS, .account = account, .gap = gap}));
}
static bool none_yet(int account) {
    for (int i = 0; i < box_count(); i++) if (box_at(i)->account == account && box_at(i)->role == ROLE_NONE) return false;
    return !(edit.on && edit.kind == IT_NEW_BOX && edit.account == account);
}
static const Role order[] = {ROLE_INBOX, ROLE_DRAFTS, ROLE_SENT, ROLE_SNOOZED, ROLE_SCHEDULED, ROLE_ARCHIVE, ROLE_JUNK, ROLE_TRASH, ROLE_TEMPLATES};
static bool is_shared(int account) { Account *a = account_get(account); return a && a->parent; }
static bool add_account(const Account *acc, const char *label) { // its heading
    char *key = arena_printf(&app.ui->frame, "sidebar.account.%d", acc->id);
    bool closed = head_closed(key);
    vec_push(&items, ((Item){.kind = IT_ACCOUNT, .id = acc->id, .account = acc->id, .label = label, .color = ink_shown(acc->color), .key = key, .closed = closed, .add = !acc->readonly, .gap = true}));
    return !closed;
}
static void add_shared(int parent) { // what others share with this account
    for (int a = 0; a < account_count(); a++) {
        Account *acc = account_at(a);
        if (acc->parent != parent) continue;
        bool any = false;
        for (int i = 0; i < box_count() && !any; i++) any = box_at(i)->account == acc->id;
        if (!any || !add_account(acc, arena_printf(&app.ui->frame, tr("Shared by %s"), sharer_name(acc)))) continue; // only a calendar, perhaps
        for (int i = 0; i < COUNT(order); i++) {
            Mailbox *b = box_role(acc->id, order[i]);
            if (b) add_role(b);
        }
        add_children(acc->id, 0, 0);
        if (edit.on && edit.kind == IT_NEW_BOX && !edit.parent && edit.account == acc->id) vec_push(&items, ((Item){.kind = IT_NEW_BOX, .icon = IC_FOLDER}));
    }
}
static void collect(void) {
    items.n = 0;
    int accounts = accounts_own();
    if (accounts > 1) add_smart(SMART_ALL_INBOXES), add_smart(SMART_STARRED);
    bool favorites = false;
    for (int i = 0; i < box_count(); i++) favorites |= box_at(i)->favorite;
    if (favorites && accounts > 1 && add_head(tr("Favourites"), "sidebar.favourites", false, 0)) {
        for (int i = 0; i < box_count(); i++) {
            Mailbox *b = box_at(i);
            if (b->favorite) vec_push(&items, ((Item){.kind = IT_BOX, .id = b->id, .label = box_title(b->id), .icon = box_icon(b->id), .count = b->unread, .account = b->account, .color = b->color ? ink_shown(b->color) : 0}));
        }
    }
    for (int a = 0; a < account_count(); a++) {
        Account *acc = account_at(a);
        if (acc->parent) continue;
        if (accounts > 1 && !add_account(acc, acc->name && *acc->name ? acc->name : acc->email)) { add_shared(acc->id); continue; }
        for (int i = 0; i < COUNT(order); i++) {
            Mailbox *b = box_role(acc->id, order[i]);
            if (b) add_role(b);
            if (order[i] == ROLE_INBOX && accounts == 1) {
                add_smart(SMART_STARRED);
                for (int k = 0; k < box_count(); k++) if (box_at(k)->favorite && box_at(k)->role == ROLE_NONE)
                    vec_push(&items, ((Item){.kind = IT_BOX, .id = box_at(k)->id, .label = box_at(k)->name, .icon = IC_FOLDER, .count = box_at(k)->unread, .account = acc->id,
                                             .color = box_at(k)->color ? ink_shown(box_at(k)->color) : 0}));
            }
        }
        if (!acc->readonly && none_yet(acc->id)) add_first(tr("New mailbox"), "sidebar.mailboxes", acc->id, accounts == 1);
        else if (accounts > 1) add_children(acc->id, 0, 0);
        else if (add_head(tr("Mailboxes"), "sidebar.mailboxes", true, acc->id)) add_children(acc->id, 0, 0);
        if (edit.on && edit.kind == IT_NEW_BOX && !edit.parent && edit.account == acc->id) vec_push(&items, ((Item){.kind = IT_NEW_BOX, .icon = IC_FOLDER}));
        add_shared(acc->id);
    }
    bool naming = edit.on && edit.kind == IT_NEW_LABEL;
    if (!label_count() && !naming) add_first(tr("New label"), "sidebar.labels", 0, true);
    else if (add_head(tr("Labels"), "sidebar.labels", true, 0) || naming) {
        for (int i = 0; i < label_count(); i++) {
            Label *l = label_at(i);
            vec_push(&items, ((Item){.kind = IT_LABEL, .id = l->id, .label = l->name, .color = ink_shown(l->color)}));
        }
        if (naming) vec_push(&items, ((Item){.kind = IT_NEW_LABEL, .color = ink_shown(inks[label_count() % COUNT(inks)])}));
    }
    if (add_head(tr("Searches"), "sidebar.searches", false, 0)) {
        add_smart(SMART_UNREAD);
        add_smart(SMART_TODAY);
        add_smart(SMART_ATTACHMENTS);
        add_smart(SMART_ALL_MAIL);
        for (int i = 0; i < saved_count(); i++) {
            const char *q;
            int id;
            const char *name = saved_at(i, &q, &id);
            vec_push(&items, ((Item){.kind = IT_SAVED, .id = id, .label = name, .icon = IC_SEARCH}));
        }
    }
    own_names();
}

// ── Naming in place ─────────────────────────────────────────────
static void edit_begin(Kind kind, int id, const char *text) {
    edit.kind = kind, edit.id = id, edit.on = edit.fresh = true;
    edit.text.n = 0;
    buf_str(&edit.text, text ? text : "");
    ui_repaint(app.ui);
}
void sidebar_rename(int box) {
    Mailbox *b = box_get(box);
    if (b && b->role == ROLE_NONE && b->may_rename) edit_begin(IT_BOX, box, b->name);
}
void sidebar_create(int account, int parent) {
    edit.account = account, edit.parent = parent;
    if (parent && box_get(parent)) box_set(parent, box_get(parent)->favorite, false, box_get(parent)->color);
    edit_begin(IT_NEW_BOX, 0, "");
}
void sidebar_name_saved(int smart) {
    setting_set("sidebar.searches", NULL);
    edit_begin(IT_SAVED, smart, box_title(smart));
}
static void edit_done(bool keep) {
    char *name = edit.text.p ? edit.text.p : "";
    while (*name == ' ') name++;
    if (keep && *name) {
        Label *l = edit.kind == IT_LABEL ? label_get(edit.id) : NULL;
        if (edit.kind == IT_BOX) box_rename(edit.id, name);
        else if (l) label_update(edit.id, name, l->color);
        else if (edit.kind == IT_SAVED) search_rename(edit.id, name);
        else if (edit.kind == IT_NEW_BOX) box_create(edit.account, name, edit.parent);
        else if (edit.kind == IT_NEW_LABEL) label_create(name, inks[label_count() % COUNT(inks)]);
    }
    edit.on = false;
    if (app.ui) ui_focus(app.ui, 0);
}
void sidebar_names_leave(void) { if (edit.on) edit_done(true); }
static void name_field(Rect r) {
    UI *ui = app.ui;
    Id id = ID("naming");
    if (edit.fresh) ui_focus(ui, id), edit.fresh = false;
    int f = ui_field(ui, id, r, &edit.text, (FieldOpt){.placeholder = edit.kind == IT_SAVED ? tr("Name of the search") : edit.kind == IT_NEW_LABEL || edit.kind == IT_LABEL ? tr("Name of the label") : tr("Name of the mailbox"), .select_all_on_focus = true});
    if (f & FIELD_ESC) edit_done(false);
    else if (f & (FIELD_ENTER | FIELD_BLUR)) edit_done(true);
}

// ── An order of one's own ───────────────────────────────────────
static int brother(const Mailbox *b, int dir) { // the next one beside it in the same mailbox, or 0
    int last = 0;
    bool past = false;
    for (int i = 0; i < box_count(); i++) {
        const Mailbox *o = box_at(i);
        if (o->account != b->account || o->parent != b->parent || o->role != ROLE_NONE) continue;
        if (o->id == b->id) { if (dir < 0) return last; past = true; }
        else if (past) return o->id;
        last = o->id;
    }
    return 0;
}
static int follow; // the mailbox that was moved by keyboard: the focus goes with it
static void step(int box, int dir) {
    const Mailbox *b = box_get(box), *to = b ? box_get(brother(b, dir)) : NULL;
    if (!to || !b->may_rename) return;
    follow = box;
    box_place(box, b->parent, dir < 0 ? to->id : brother(to, 1));
}

// ── Menus ───────────────────────────────────────────────────────
enum { M_RENAME = 1, M_NEW, M_NEW_INSIDE, M_FAVORITE, M_READ, M_EMPTY, M_DELETE, M_TOP, M_UP, M_DOWN, M_SHARE, M_COLOR = 100 };
static void item_menu(void) {
    UI *ui = app.ui;
    Id id = ID("item menu");
    if (!ui_menu_is_open(ui, id)) return;
    MenuItem m[32];
    int n = 0;
    bool shared = menu.kind == IT_BOX && menu.id > 0 && box_get(menu.id) && is_shared(box_get(menu.id)->account);
    Mailbox *b = menu.kind == IT_BOX && menu.id > 0 ? box_get(menu.id) : NULL;
    Label *l = menu.kind == IT_LABEL ? label_get(menu.id) : NULL;
    if (menu.kind == IT_BOX) {
        m[n++] = (MenuItem){.label = tr("Mark all as read"), .icon = IC_READ, .id = M_READ, .disabled = !box_unread(menu.id) || (shared && !b->may_seen)};
        if (b && b->role == ROLE_NONE) {
            m[n++] = (MenuItem){.label = b->favorite ? tr("Remove from favourites") : tr("Add to favourites"), .icon = IC_STAR, .id = M_FAVORITE};
            m[n++] = (MenuItem){0};
            m[n++] = (MenuItem){.label = tr("New mailbox inside"), .icon = IC_PLUS, .id = M_NEW_INSIDE, .disabled = shared && !b->may_child};
            m[n++] = (MenuItem){.label = tr("Rename"), .icon = IC_COMPOSE, .id = M_RENAME, .disabled = !b->may_rename};
            if (brother(b, -1) || brother(b, 1)) {
                m[n++] = (MenuItem){.label = tr("Move up"), .icon = IC_ARROW_UP, .id = M_UP, .shortcut = key_text("alt+up"), .disabled = !brother(b, -1) || !b->may_rename};
                m[n++] = (MenuItem){.label = tr("Move down"), .icon = IC_ARROW_DOWN, .id = M_DOWN, .shortcut = key_text("alt+down"), .disabled = !brother(b, 1) || !b->may_rename};
            }
            if (b->parent) m[n++] = (MenuItem){.label = tr("Move to the top level"), .icon = IC_FOLDER, .id = M_TOP, .disabled = !b->may_rename};
        }
        if (b && may_share(SHARE_BOX, b->id)) m[n++] = (MenuItem){.label = tr("Share"), .icon = IC_PEOPLE, .id = M_SHARE};
        if (b && (b->role == ROLE_TRASH || b->role == ROLE_JUNK)) m[n++] = (MenuItem){.label = b->role == ROLE_TRASH ? tr("Empty the trash") : tr("Empty spam"), .icon = IC_TRASH, .id = M_EMPTY, .danger = true, .disabled = !b->total || (shared && !b->may_remove)};
    } else m[n++] = (MenuItem){.label = tr("Rename"), .icon = IC_COMPOSE, .id = M_RENAME};
    int colors = -1;
    if (b || l) {
        colors = n;
        m[n++] = (MenuItem){.label = tr("Colour"), .icon = IC_PALETTE, .id = M_COLOR};
    }
    if (l || menu.kind == IT_SAVED || (b && b->role == ROLE_NONE)) {
        m[n++] = (MenuItem){0};
        m[n++] = (MenuItem){.label = tr("Delete"), .icon = IC_TRASH, .id = M_DELETE, .danger = true, .disabled = b && !b->may_delete};
    }
    int top = n;
    if (colors >= 0) {
        u32 now = b ? b->color : l->color;
        m[colors].submenu = n;
        for (int i = 0; i < COUNT(inks); i++) m[n++] = (MenuItem){.label = tr(ink_names[i]), .dot = ink_shown(inks[i]), .id = M_COLOR + 1 + i, .checked = (now & 0xFFFFFF) == inks[i]};
        if (b) m[n++] = (MenuItem){.label = tr("None"), .id = M_COLOR + 20, .checked = !b->color};
        m[colors].submenu_n = n - top;
    }
    const char *why = b ? box_why(b->id) : NULL;
    if (why) m[n++] = (MenuItem){0}, m[n++] = (MenuItem){.label = why}, top = n; // what is grey above
    int c = ui_menu(ui, id, m, top, false);
    u32 color = c == M_COLOR + 20 ? 0 : c > M_COLOR && c <= M_COLOR + COUNT(inks) ? inks[c - M_COLOR - 1] : 0;
    switch (c) {
    case 0: break;
    case M_READ: {
        const char *before = act_last();
        act_left_alone();
        box_mark_read(menu.id);
        deed_said(before);
        break;
    }
    case M_RENAME: if (l) edit_begin(IT_LABEL, l->id, l->name); else if (menu.kind == IT_SAVED) sidebar_name_saved(menu.id); else sidebar_rename(menu.id); break;
    case M_FAVORITE: if (b) box_set(b->id, !b->favorite, b->collapsed, b->color); break;
    case M_NEW_INSIDE: if (b) sidebar_create(b->account, b->id); break;
    case M_TOP: if (b) box_place(b->id, 0, 0); break;
    case M_UP: step(menu.id, -1); break;
    case M_DOWN: step(menu.id, 1); break;
    case M_EMPTY: ask_empty(menu.id); break;
    case M_SHARE: share_open(SHARE_BOX, menu.id); break;
    case M_DELETE:
        if (l) ask_delete_label(l->id);
        else if (menu.kind == IT_SAVED) { search_unsave(menu.id); if (app.query.box == menu.id) cmd_run(CMD_GO_INBOX); }
        else ask_delete_box(menu.id);
        break;
    default:
        if (b) box_set(b->id, b->favorite, b->collapsed, color);
        else if (l) label_update(l->id, arena_strndup(&ui->frame, l->name, strlen(l->name)), color);
    }
}

// ── One line ────────────────────────────────────────────────────
static int stop; // the one line that Tab comes to: the arrows walk to the others
static void head_draw(const Item *it, Rect r, int index) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    Id id = ID("item %d", index);
    Hit h = ui_hit(ui, id, r);
    if (index == stop) ui_focusable(ui, id, r);
    ui_access(ui, id, r, "button", it->label, it->icon ? NULL : it->closed ? "collapsed" : "expanded");
    float x = r.x + 20;
    if (it->icon) {
        if (h.hover) dl_rect(ui->d, inset(r, 8, 1), t->hover, 6);
        dl_icon(ui->d, it->icon, x, r.y + (r.h - 16) / 2, 16, t->text2);
        ui_text(ui, rect(r.x + 48, r.y, r.w - 64, r.h), T_BODY, t->text2, -1, it->label);
        if (index == stop && ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(r, 8, 1), 6);
        if (!h.clicked) return;
        setting_set(it->key, NULL); // it may have been closed when there were some
        if (it->account) sidebar_create(it->account, 0); else edit_begin(IT_NEW_LABEL, 0, "");
        return;
    }
    if (it->kind == IT_ACCOUNT && is_shared(it->account)) ui_tooltip(ui, id, r, account_get(it->account)->email); // the heading has the short name
    if (it->kind == IT_ACCOUNT) {
        account_dot(x + 4, r.y + r.h / 2, it->color);
        x += 28;
    }
    Rect plus = rect(r.x + r.w - 40, r.y + (r.h - 28) / 2, 28, 28);
    bool hover = h.hover || (it->add && ui_hover(ui, ID("plus %d", index), plus));
    ui_text(ui, rect(x, r.y, r.w - 80, r.h), it->kind == IT_ACCOUNT ? T_BODY_MED : T_SMALL, it->kind == IT_ACCOUNT ? t->text : t->text2, -1, it->label);
    float after = x + MIN(text_width_l(ui->d, ui_type(ui, it->kind == IT_ACCOUNT ? T_BODY_MED : T_SMALL), it->label, -1), r.w - 80) + 4;
    if (hover || it->closed) dl_icon(ui->d, it->closed ? IC_CHEVRON_RIGHT : IC_CHEVRON_DOWN, after, r.y + (r.h - 16) / 2, 16, t->text2);
    if (it->add && hover && ui_icon_button(ui, ID("plus %d", index), plus, IC_PLUS, it->account ? tr("New mailbox") : tr("New label"), BTN_QUIET | BTN_SMALL)) {
        if (it->closed) setting_set(it->key, NULL);
        if (it->account) sidebar_create(it->account, 0);
        else edit_begin(IT_NEW_LABEL, 0, "");
        return;
    }
    if (index == stop && ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(r, 8, 1), 6);
    if (h.clicked) setting_set(it->key, it->closed ? NULL : "closed");
    size_t n;
    const int *moved = it->kind == IT_ACCOUNT || it->account ? ui_drop(ui, r, MIME_BOX, &n) : NULL;
    if (moved && n == sizeof(int) && box_get(*moved) && box_get(*moved)->account == it->account) { // as the first one
        int first = 0;
        for (int i = 0; i < box_count() && !first; i++) if (box_at(i)->account == it->account && !box_at(i)->parent && box_at(i)->role == ROLE_NONE) first = box_at(i)->id;
        if (first != *moved) box_place(*moved, 0, first);
    }
}

static bool below(int box, int ancestor) { // a mailbox cannot go into itself
    for (int depth = 0; box && depth < 16; depth++) {
        if (box == ancestor) return true;
        Mailbox *b = box_get(box);
        box = b ? b->parent : 0;
    }
    return false;
}
// A mailbox dragged over another one: in the middle it goes inside, at the edges a line shows where it would stand
static int carried;
static struct { bool on; float x, y; } mark;
// Around the line that would take what is held over it; in the light yellow alone is not seen
static void drop_ring(UI *ui, Rect r) {
    if (ui->t->accent_line == ui->t->accent) dl_border(ui->d, r, ui->t->accent, 6, 1.5f);
    else ui_focus_ring(ui, inset(r, 4, 4), 2);
}
static void box_drop(const Item *it, const Mailbox *b, Rect r) {
    UI *ui = app.ui;
    const Mailbox *m = ui_drag_over(ui, r, MIME_BOX) ? box_get(carried) : NULL;
    if (!m || m->account != b->account) return;
    float at = (ui->my - r.y) / r.h;
    int parent = b->id, before = 0;
    bool line = it->ours && (at < .3f || at > .7f), inside = line && at > .5f && it->parent && !it->closed; // under an open one its first child comes next
    if (inside) for (int i = 0; i < box_count() && !before; i++) if (box_at(i)->parent == b->id) before = box_at(i)->id;
    if (line && !inside) parent = b->parent, before = at < .5f ? b->id : brother(b, 1);
    if (before == m->id) before = brother(m, 1); // right above itself: where it is
    bool stays = line && parent == m->parent && before == brother(m, 1);
    if (below(parent, m->id) || (!line && parent == m->parent) || (is_shared(b->account) && parent != m->parent && parent && !box_get(parent)->may_child)) return;
    if (!line) drop_ring(ui, inset(r, 8, 1));
    else if (!stays) mark.on = true, mark.x = r.x + 20 + (float)(it->depth + inside) * 16, mark.y = at < .5f ? r.y : r.y + r.h;
    size_t bytes;
    int id = m->id;
    if (ui_drop(ui, r, MIME_BOX, &bytes) && !stays) box_place(id, parent, before);
}
bool list_take_files(Rect r, int box); // list.c: dropped from another program
static bool copies; // letters held over this line would be copied there
// Each account has an archive, a trash and a spam mailbox of its own, and a letter finds it, whichever of them one meets.
// Into others it goes over, also into another account
static bool each_its_own(const Mailbox *b) { return b->role == ROLE_ARCHIVE || b->role == ROLE_TRASH || b->role == ROLE_JUNK; }
static bool any_from(const Mailbox *b) {
    const int *v;
    for (int i = 0, n = list_dragged(&v); i < n; i++) if (email_get(v[i]) && (email_get(v[i])->account == b->account || act_crosses(v[i], b->id))) return true;
    return each_its_own(b);
}
static const Mailbox *lent_from(void) { // the mailbox looked at, when it is somebody else's: he may allow less
    const Mailbox *b = mailbox_meant() > 0 ? box_get(mailbox_meant()) : NULL;
    return b && is_shared(b->account) ? b : NULL;
}
static void drop_said(const int *v, int n, const Mailbox *b, const char *before, bool more) { // what came of it, or why nothing did; more: it has said so itself
    int strange = 0;
    for (int i = 0; i < n; i++) {
        const Email *e = email_get(v[i]);
        strange += e && b && !each_its_own(b) && e->account != b->account && e->flags & F_DRAFT;
    }
    if (act_last() != before) {
        clear_selection();
        if (app.thread && !row_of_thread(app.thread)) app.thread = 0;
        if (!more) toast_undo();
    } else if (letters_wait(v, n)) return;
    else if (!more) deed_said(before); // why nothing was done
    if (strange) ui_toast(app.ui, drafts_stay_text(), NULL, NULL, NULL);
}
// What was let go of over a mailbox when nobody can tell whether Ctrl was down: then it is asked, and until then nothing happens
#define WHICH (hash_str("move or copy") >> 2 | 1)
static struct { int *v, n, box, from; } asked;
static void ask_which(const int *v, int n, int box) {
    free(asked.v);
    asked.v = memcpy(xmalloc((size_t)n * sizeof *v), v, (size_t)n * sizeof *v), asked.n = n, asked.box = box, asked.from = mailbox_meant();
    ui_menu_open(app.ui, WHICH, app.ui->mx, app.ui->my);
}
static void which_menu(void) {
    const Mailbox *b = box_get(asked.box);
    if (!b || !ui_menu_is_open(app.ui, WHICH)) return;
    const MenuItem m[] = {{.label = box_title(b->id)}, {.label = tr("Move to a mailbox"), .icon = IC_FOLDER, .id = 1}, {.label = tr("Copy to a mailbox"), .icon = IC_COPY, .id = 2}};
    const int got = ui_menu(app.ui, WHICH, m, COUNT(m), false);
    if (!got) return;
    const char *before = act_last();
    act_left_alone();
    if (got == 2) act_copy(asked.v, asked.n, b->id);
    else if (b->role == ROLE_ARCHIVE) act_archive_from(asked.v, asked.n, asked.from);
    else act_move_from(asked.v, asked.n, b->id, asked.from);
    drop_said(asked.v, asked.n, b, before, false);
}
static void drop_on(const Item *it, Rect r) {
    UI *ui = app.ui;
    size_t bytes;
    Mailbox *b = it->kind == IT_BOX && it->id > 0 ? box_get(it->id) : NULL;
    bool takes = it->kind == IT_LABEL || (b && (b->may_add || !is_shared(b->account)) && b->role != ROLE_SNOOZED && b->role != ROLE_SCHEDULED && b->role != ROLE_DRAFTS) || it->id == SMART_STARRED;
    if (takes && b && list_take_files(r, b->id)) {
        dl_rect(ui->d, inset(r, 8, 1), ui->t->accent_soft, 6);
        drop_ring(ui, inset(r, 8, 1));
        b = box_get(it->id);
    }
    const Mailbox *lent = lent_from();
    const bool copying = ui->mods & MOD_CTRL || (lent && !lent->may_remove); // out of that one letters can only be copied
    if (lent && !b && !lent->may_keywords) takes = false;
    const int *held_v;
    if (takes && b && !any_from(b)) { // it does not light up; let go of here, a word says why
        const int *v = ui_drop(ui, r, "emails", &bytes);
        if (v) drop_said(v, (int)(bytes / sizeof(int)), b, act_last(), false);
        takes = false;
    }
    const int held_n = takes && ui_dragging(ui, "emails") ? list_dragged(&held_v) : 0;
    if (held_n) { // the same where the rights do not allow it with any of them
        int *w = arena_alloc(&ui->frame, (size_t)held_n * sizeof *w);
        memcpy(w, held_v, (size_t)held_n * sizeof *w);
        const Deed d = !b ? DEED_FLAG : copying ? DEED_COPY : b->role == ROLE_TRASH ? DEED_DELETE : b->role == ROLE_JUNK ? DEED_JUNK : DEED_MOVE;
        MayNot no;
        if (!act_allowed(d, w, held_n, b ? b->id : 0, mailbox_meant(), &no) && no.n) {
            if (ui_drop(ui, r, "emails", &bytes)) ui_toast(ui, may_not_text(&no), NULL, NULL, NULL);
            takes = false;
        }
    }
    if (b && (b->role == ROLE_TRASH || b->role == ROLE_JUNK) && copying) takes = false; // a copy there would hide the letter everywhere: one goes there or not
    if (takes && ui_drag_over(ui, r, "emails")) {
        dl_rect(ui->d, inset(r, 8, 1), ui->t->accent_soft, 6);
        drop_ring(ui, inset(r, 8, 1));
        copies = b && copying;
        if (it->parent && it->closed) {
            if (hold.kind != it->kind || hold.id != it->id) hold.kind = it->kind, hold.id = it->id, hold.since = ui->now;
            if (ui->now - hold.since > .7) box_set(b->id, b->favorite, false, b->color), b = box_get(it->id);
            else ui_repaint_in(ui, .1);
        }
    }
    const int *v = takes ? ui_drop(ui, r, "emails", &bytes) : NULL;
    if (v && bytes >= sizeof(int)) {
        int n = (int)(bytes / sizeof(int));
        const bool unsure = b && it->kind == IT_BOX && ui_drop_unsure(ui) && !(lent && !lent->may_remove); // also when Ctrl was down at the beginning; out of one where nothing can be taken away it is a copy in any case
        if (unsure && (b->role == ROLE_TRASH || b->role == ROLE_JUNK)) return; // with Ctrl nothing goes there
        if (unsure) { ask_which(v, n, b->id); return; }
        const char *before = act_last();
        act_left_alone();
        if (it->kind == IT_LABEL) act_label(v, n, it->id, true);
        else if (!b) act_flag(v, n, F_STAR, true);
        else if (copying) act_copy(v, n, b->id);
        else if (b->role == ROLE_TRASH) letters_trash((int *)v, n); // out of the mailbox that is looked at, and no other; where none is meant the whole conversation
        else if (b->role == ROLE_JUNK) act_junk(v, n, true);
        else if (b->role == ROLE_ARCHIVE) act_archive_from(v, n, mailbox_meant());
        else act_move_from(v, n, b->id, mailbox_meant());
        drop_said(v, n, b, before, b && b->role == ROLE_TRASH); // that one has said more
    }
    if (b && b->role == ROLE_NONE) box_drop(it, b, r);
}
static void take_drop(const Item *it, Rect r) {
    ui_drop_for(app.ui, (u64)it->kind << 32 | (u32)it->id);
    drop_on(it, r);
    ui_drop_for(app.ui, 0);
}
static bool item_current(const Item *it) {
    if (app.view != VIEW_MAIL || app.search[0]) return false;
    return it->kind == IT_LABEL ? app.query.label == it->id : !app.query.label && app.query.box == it->id;
}
static void item_run(const Item *it) {
    if (it->kind == IT_LABEL) go_label(it->id);
    else go_box(it->id);
}
static void item_draw(const Item *it, Rect r, int index) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    float x = r.x + 20 + (float)it->depth * 16;
    if (it->kind == IT_NEW_BOX || it->kind == IT_NEW_LABEL || (edit.on && edit.kind == it->kind && edit.id == it->id)) {
        if (it->icon) dl_icon(ui->d, it->icon, x - 1, r.y + 7, 18, t->text2);
        else dl_circle(ui->d, x + 8, r.y + ITEM_H / 2, 4.5f, it->color);
        name_field(rect(x + 24, r.y + 1, r.x + r.w - 12 - x - 24, 30));
        return;
    }
    Id id = ID("item %d", index);
    Rect wash = inset(r, 8, 1);
    bool current = item_current(it);
    Rect arrow = rect(x - 14, r.y + 8, 14, 16);
    bool on_arrow = it->parent && ui_hover(ui, ID("arrow %d", index), inset(arrow, -2, -6));
    Hit h = ui_hit(ui, id, r);
    if (index == stop) ui_focusable(ui, id, r);
    ui_access(ui, id, r, "treeitem", it->label, current ? "selected" : NULL);
    if (it->count) ui_access_hint(ui, id, arena_printf(&ui->frame, "%d", it->count)); // as a value "1" would mean: selected
    if (current) dl_rect(ui->d, wash, t->select, 6);
    else if (h.hover) dl_rect(ui->d, wash, t->hover, 6);
    copies = false;
    take_drop(it, r);
    if (it->parent) {
        Hit a = ui_hit(ui, ID("arrow %d", index), inset(arrow, -2, -6));
        dl_icon(ui->d, it->closed ? IC_CHEVRON_RIGHT : IC_CHEVRON_DOWN, arrow.x - 1, arrow.y + 1, 14, on_arrow || a.hover ? t->text : t->text3);
        Mailbox *b = box_get(it->id);
        if (a.clicked && b) box_set(b->id, b->favorite, !b->collapsed, b->color);
    }
    bool unread = it->count > 0 && it->icon != IC_DRAFT && it->icon != IC_SNOOZE && it->icon != IC_CLOCK;
    if (it->icon) dl_icon(ui->d, it->parent && !it->closed ? IC_FOLDER_OPEN : it->icon, x - 1, r.y + 7, 18, it->color ? it->color : current ? t->text : t->text2);
    else dl_circle(ui->d, x + 8, r.y + ITEM_H / 2, 4.5f, it->color);
    float right = r.x + r.w - 20;
    if (copies) {
        const char *say = tr("Copy");
        float w = text_width_l(ui->d, ui_type(ui, T_SMALL), say, -1);
        ui_text(ui, rect(right - w - 1, r.y, w + 1, r.h), T_SMALL, t->text, 1, say);
        ui_access(ui, ID("copies"), r, "label", say, NULL);
        right -= w + 8;
    } else if (it->count) {
        const char *n = it->count > 9999 ? "9999+" : arena_printf(&ui->frame, "%d", it->count);
        float w = text_width_l(ui->d, ui_type(ui, T_SMALL), n, -1);
        ui_text(ui, rect(right - w - 1, r.y, w + 1, r.h), T_SMALL, unread ? t->text : t->text2, 1, n);
        right -= w + 8;
    }
    if (it->trouble) {
        dl_icon(ui->d, IC_WARNING, right - 16, r.y + 8, 16, it->trouble > 1 ? t->danger : t->warn);
        ui_access_hint(ui, id, it->why);
        right -= 24;
    }
    const Mailbox *here = it->kind == IT_BOX && it->id > 0 ? box_get(it->id) : NULL;
    if (here && here->shared) shared_sign(right - 14, r.y + 9), right -= 22, ui_access_hint(ui, id, it->trouble ? it->why : it->count ? arena_printf(&ui->frame, "%d, %s", it->count, tr("Shared with others")) : tr("Shared with others"));
    ui_text(ui, rect(x + 28, r.y, right - x - 28, r.h), unread || current ? T_BODY_MED : T_BODY, t->text, -1, it->label);
    if (index == stop && ui_focus_visible(ui, id)) ui_focus_ring(ui, wash, 6);
    if (h.clicked) item_run(it);
    if (h.double_clicked && it->kind == IT_BOX && it->id > 0) sidebar_rename(it->id);
    if (h.right_clicked && (it->kind != IT_BOX || it->id > 0 || it->count)) {
        menu.kind = it->kind, menu.id = it->id;
        ui_menu_open(ui, ID("item menu"), ui->mx, ui->my);
    }
    Mailbox *b = it->kind == IT_BOX && it->id > 0 ? box_get(it->id) : NULL;
    if (h.dragging && b && b->role == ROLE_NONE && b->may_rename && !ui_dragging(ui, MIME_BOX)) carried = it->id, ui_drag_begin(ui, MIME_BOX, &it->id, sizeof(int), b->name, 1);
}

// ── The column ──────────────────────────────────────────────────
static void storage(Rect r) {
    UI *ui = app.ui;
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    Account *a = b ? account_get(b->account) : account_count() ? account_at(0) : NULL;
    if (!a || !a->quota_total) return;
    float share = CLAMP((float)((double)a->quota_used / (double)a->quota_total), 0, 1);
    char used[24], total[24];
    size_text(used, sizeof used, a->quota_used);
    size_text(total, sizeof total, a->quota_total);
    Color c = share > .95f ? ui->t->danger : share > .85f ? ui->t->warn : ui->t->text3;
    ui_textf(ui, rect(r.x + 20, r.y + 8, r.w - 40, 20), T_TINY, ui->t->text2, -1, tr("%s of %s used"), used, total);
    Rect bar = rect(r.x + 20, r.y + 32, r.w - 40, 3);
    dl_rect(ui->d, bar, ui->t->line, 1.5f);
    dl_rect(ui->d, rect(bar.x, bar.y, MAX(3, bar.w * share), 3), c, 1.5f);
}
static bool has_quota(void) {
    for (int i = 0; i < account_count(); i++) if (account_at(i)->quota_total) return true;
    return false;
}
static void bottom_row(Rect r) {
    UI *ui = app.ui;
    static const struct { View view; Icon icon; Cmd cmd; const char *name; } views[] = {
        {VIEW_MAIL, IC_INBOX, CMD_GO_MAIL, "Mail"}, {VIEW_CALENDAR, IC_CALENDAR, CMD_GO_CALENDAR, "Calendar"}, {VIEW_CONTACTS, IC_CONTACTS, CMD_GO_CONTACTS, "Contacts"},
    };
    for (int i = 0; i < COUNT(views); i++) {
        const char *key = cmd_key(views[i].cmd), *name = tr(views[i].name);
        if (ui_icon_button(ui, ID("view %d", i), rect(r.x + 12 + (float)i * 40, r.y + 8, 36, 32), views[i].icon,
                           key ? arena_printf(&ui->frame, "%s|%s", name, key_text(key)) : name, app.view == views[i].view ? BTN_ON : 0)) cmd_run(views[i].cmd);
    }
    if (ui_icon_button(ui, ID("settings"), rect(r.x + r.w - 12 - 32, r.y + 8, 32, 32), IC_SETTINGS, cmd_tip(CMD_SETTINGS), 0)) cmd_run(CMD_SETTINGS);
}

void view_sidebar(Rect r) {
    UI *ui = app.ui;
    ui_push_id(ui, ID("sidebar"));
    dl_rect(ui->d, r, ui->t->ink, 0);
    Rect bar = cut_top(&r, BAR_H);
    const char *label = app.view == VIEW_CALENDAR ? tr("New event") : app.view == VIEW_CONTACTS ? tr("New contact") : tr("New letter");
    Icon icon = app.view == VIEW_CALENDAR || app.view == VIEW_CONTACTS ? IC_PLUS : IC_COMPOSE;
    Rect button = rect(bar.x + 12, bar.y + 8, bar.w - 24, 36);
    const bool kept = app.view == VIEW_CALENDAR ? calendars_kept() : app.view != VIEW_CONTACTS || contacts_kept(); // else what is written would be lost
    if (kept && ui_button(ui, ID("compose"), button, icon, label, app.view == VIEW_CONTACTS ? BTN_PLAIN : BTN_PRIMARY)) cmd_run(CMD_COMPOSE); // a contact has its own yellow button

    Rect foot = cut_bottom(&r, 48);
    if (has_quota()) storage(cut_bottom(&r, 44));
    float bottom = r.y + r.h;
    cut_top(&r, 4);
    void (*side)(Rect) = app.view == VIEW_CALENDAR ? calendar_sidebar : app.view == VIEW_CONTACTS ? contacts_sidebar : NULL;
    if (side) {
        ui_push_clip(ui, r, 0);
        side(r);
        ui_pop_clip(ui);
        bottom_row(foot);
        ui_pop_id(ui);
        return;
    }
    collect();
    which_menu();
    item_menu(); // before the rows: the press that opens it must not reach it
    float h = 0;
    for (int i = 0; i < items.n; i++) h += ITEM_H + (items.v[i].gap ? 12 : 0);
    Id sid = ID("mailboxes");
    int focused = -1;
    for (int i = 0; i < items.n; i++) if (ui_has_focus(ui, ID("item %d", i))) focused = i;
    for (int i = 0; i < items.n && follow && focused >= 0; i++)
        if (items.v[i].kind == IT_BOX && items.v[i].id == follow && items.v[i].ours) ui_focus(ui, ID("item %d", i)), focused = i, follow = 0;
    follow = 0;
    if (focused >= 0) { // arrows walk the tree while it has the focus
        int to = focused;
        while (ui_key(ui, KEY_DOWN, 0)) to = MIN(to + 1, items.n - 1); // several may have come since the last frame
        while (ui_key(ui, KEY_UP, 0)) to = MAX(to - 1, 0);
        const Item *it = &items.v[focused];
        Mailbox *b = it->kind == IT_BOX && it->id > 0 ? box_get(it->id) : NULL;
        if (b && it->parent && ui_key(ui, KEY_RIGHT, 0)) box_set(b->id, b->favorite, false, b->color);
        if (b && it->parent && ui_key(ui, KEY_LEFT, 0)) box_set(b->id, b->favorite, true, b->color);
        if (b && ui_key(ui, KEY_F2, 0)) sidebar_rename(b->id);
        for (int dir = -1; dir <= 1; dir += 2)
            while (b && b->role == ROLE_NONE && ui_key(ui, dir < 0 ? KEY_UP : KEY_DOWN, MOD_ALT)) step(b->id, dir), b = box_get(it->id), ui_repaint(ui);
        if (to != focused) {
            float y = 0;
            for (int i = 0; i < to; i++) y += ITEM_H + (items.v[i].gap ? 12 : 0);
            ui_focus(ui, ID("item %d", to));
            ui_scroll_to(ui, sid, y, ITEM_H + 12);
            focused = to;
        }
    }
    stop = focused;
    for (int i = 0; i < items.n && stop < 0; i++) if (item_current(&items.v[i])) stop = i; // the open mailbox
    stop = MAX(stop, 0);
    Scroll s = ui_scroll_begin(ui, sid, r, h + 8);
    float y = r.y - *s.offset;
    int n = items.n;
    for (int i = 0; i < n; i++) {
        Item it = items.v[i]; // a copy: running one may change the list
        if (it.gap) y += 12;
        Rect line = rect(r.x, y, r.w, ITEM_H);
        y += ITEM_H;
        if (i != stop && (line.y > r.y + r.h || line.y + line.h < r.y)) continue;
        if (it.kind == IT_HEAD || it.kind == IT_ACCOUNT) head_draw(&it, line, i);
        else item_draw(&it, line, i);
    }
    if (mark.on) {
        dl_rect(ui->d, rect(mark.x + 4, mark.y - 1, r.x + r.w - 12 - mark.x - 4, 2), ui->t->accent_line, 1);
        dl_circle(ui->d, mark.x + 3, mark.y, 3, ui->t->accent_line);
        mark.on = false;
    }
    ui_scroll_end(ui, &s);
    if (y > bottom + 1) dl_rect(ui->d, rect(r.x, bottom, r.w, 1), ui->t->line, 0); // more below
    bottom_row(foot);
    ui_pop_id(ui);
}
