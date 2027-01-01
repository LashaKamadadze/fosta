// The address book: the list with its letters, and the sheet of one person,
// addressed like an envelope with their stamp in the corner.
#include "app/contacts.h"
#include "app/calendar.h"
#include "app/compose.h" // uri_list_paths
#include "app/shell.h"
#include "base/loop.h"
#include "sys/sys.h"
#include <math.h>
#include <time.h>

enum { G_ALL = 0, G_FAVORITES = -1 };
static struct {
    int open;            // the one on the sheet
    int group;           // G_*, or a group's id
    Buf search;
    Vec(int) marked;     // more than one: ctrl and shift
    int from;            // where shift counts from
    int menu_for;
    float letter_y;
    bool focus_search, reveal, ask_delete, ask_group;
    bool narrow_open;    // in one column: the sheet covers the list
    // The filtered list, until something changes
    u64 version;
    char key[160];
    Vec(int) ids;
    Vec(u32) letters;    // under which each of them stands; '*': the favourites
    int favorites;       // how many stand first
    // Of everybody, as long as the contacts_stamp is the one of all_of: read from one place, for with every letter typed all of them are asked
    u64 all_of, hay_of;
    Vec(struct { int id; u32 letter; bool starred; size_t hay; }) all; // hay: where in hay his contact_hay begins
    struct Kept { u64 since, hay_since; size_t hay; u32 hay_n, letter; bool starred, group; } *kept; // by id: made anew only for those who are different (contact_since)
    int n_kept;
    Buf hay;             // only once somebody searches
    Vec(int) groups;
    int starred;
} v;

// ── Small things ────────────────────────────────────────────────
static const char *name_of(const Contact *c) {
    if (c->name && *c->name) return c->name;
    if (c->emails.n) return c->emails.v[0].value;
    return c->company && *c->company ? c->company : tr("No name");
}
static Addr addr_of(const Contact *c) { return (Addr){(char *)name_of(c), c->emails.n ? c->emails.v[0].value : (char *)name_of(c)}; }
void write_to(const char *name, const char *email) {
    Draft d = {0};
    Addr a = {xstrdup(name), xstrdup(email)};
    vec_push(&d.to, a);
    compose_open(&d);
}
void see_all_mail(const char *email) {
    app.view = VIEW_MAIL;
    app.thread = 0;
    do_search(arena_printf(&app.ui->frame, "from:%s OR to:%s", email, email));
}
static void copy_text(const char *s) {
    clip_set(&(ClipItem){"text/plain;charset=utf-8", s, strlen(s)}, 1);
    ui_toast(app.ui, tr("Copied"), NULL, NULL, NULL);
}
static void call_phone(const char *number) {
    char uri[64] = "tel:";
    phone_plain(number, uri + 4, sizeof uri - 4);
    open_uri(uri, NULL);
}

// ── The list ────────────────────────────────────────────────────
static int int_cmp(const void *a, const void *b) { const int x = *(const int *)a, y = *(const int *)b; return (x > y) - (x < y); }
static void all_update(void) {
    if (v.all_of == contacts_stamp() && v.all_of) return;
    v.all_of = contacts_stamp();
    v.all.n = v.groups.n = v.starred = 0;
    for (int i = 0, n = contact_count(); i < n; i++) {
        const int id = contact_id_at(i);
        if (id >= v.n_kept) {
            const int room = MAX(id + 64, v.n_kept * 2);
            v.kept = xrealloc(v.kept, (size_t)room * sizeof *v.kept);
            memset(v.kept + v.n_kept, 0, (size_t)(room - v.n_kept) * sizeof *v.kept);
            v.n_kept = room;
        }
        struct Kept *k = &v.kept[id];
        if (k->since != contact_since(id)) {
            const Contact *c = contact_get(id);
            k->since = contact_since(id), k->group = c->is_group, k->starred = c->favorite, k->letter = c->is_group ? 0 : contact_letter(c);
        }
        if (k->group) { vec_push(&v.groups, id); continue; }
        vec_push(&v.all, ((typeof(*v.all.v)){id, k->letter, k->starred, 0}));
        v.starred += k->starred;
    }
}
static void hay_update(void) { // what the search looks through, of those who are different now; of the others it is there still
    if (v.hay_of == v.all_of) return;
    v.hay_of = v.all_of;
    size_t live = 0;
    for (int i = 0; i < v.all.n; i++) {
        struct Kept *k = &v.kept[v.all.v[i].id];
        if (k->hay_since != k->since) {
            k->hay_since = k->since, k->hay = v.hay.n;
            contact_hay(contact_get(v.all.v[i].id), &v.hay);
            k->hay_n = (u32)(v.hay.n - k->hay);
        }
        live += k->hay_n;
    }
    Buf fresh = {0};
    const bool tidy = v.hay.n > 2 * live + 4096;
    for (int i = 0; i < v.all.n; i++) {
        struct Kept *k = &v.kept[v.all.v[i].id];
        if (tidy) { const size_t at = fresh.n; buf_add(&fresh, v.hay.p + k->hay, k->hay_n); k->hay = at; }
        v.all.v[i].hay = k->hay;
    }
    if (tidy) buf_free(&v.hay), v.hay = fresh;
}
static void list_update(void) {
    char key[160];
    snprintf(key, sizeof key, "%d|%.140s", v.group, v.search.p ? v.search.p : "");
    if (v.version == contacts_stamp() && !strcmp(key, v.key) && v.version) return;
    v.version = contacts_stamp();
    memcpy(v.key, key, sizeof key);
    v.ids.n = 0;
    if (v.group > 0 && !contact_get(v.group)) v.group = G_ALL;
    const Contact *g = v.group > 0 ? contact_get(v.group) : NULL;
    Vec(int) in = {0}; // who is in the group, in order: asked of everybody
    for (int i = 0; g && i < g->members.n; i++) vec_push(&in, g->members.v[i]);
    if (in.n) qsort(in.v, (size_t)in.n, sizeof *in.v, int_cmp);
    typedef struct { int id; u32 letter; } Row;
    Vec(Row) part[3] = {0}; // favourites, the letters, and those without one; in a search as it is written first, then the other alphabet
    all_update();
    if (v.search.n) hay_update();
    Sought sought;
    sought_begin(v.search.p, &sought);
    for (int i = 0; i < v.all.n; i++) {
        const typeof(*v.all.v) *c = &v.all.v[i];
        if ((v.group == G_FAVORITES && !c->starred) || (g && !(in.n && bsearch(&c->id, in.v, (size_t)in.n, sizeof *in.v, int_cmp)))) continue;
        const int how = v.search.n ? hay_matches(v.hay.p + c->hay, &sought) : c->starred && v.group == G_ALL ? 0 : c->letter == '#' ? 2 : 1;
        if (how || !v.search.n) vec_push(&part[how], ((Row){c->id, how ? c->letter : '*'}));
    }
    vec_free(&in);
    sought_end(&sought);
    v.letters.n = 0;
    v.favorites = part[0].n;
    for (int k = 0; k < 3; k++) { for (int i = 0; i < part[k].n; i++) vec_push(&v.ids, part[k].v[i].id), vec_push(&v.letters, part[k].v[i].letter); vec_free(&part[k]); }
    int still = 0;
    for (int i = 0; i < v.marked.n; i++) if (contact_get(v.marked.v[i])) v.marked.v[still++] = v.marked.v[i];
    v.marked.n = still;
    if (v.open && !contact_get(v.open)) v.open = 0, v.narrow_open = false;
}
static int row_of(int id) { // the last one: under its letter rather than among the favourites
    for (int i = v.ids.n - 1; i >= 0; i--) if (v.ids.v[i] == id) return i;
    return -1;
}
static bool is_marked(int id) {
    for (int i = 0; i < v.marked.n; i++) if (v.marked.v[i] == id) return true;
    return false;
}
static void open_one(int id) {
    v.open = id;
    v.from = id;
    v.marked.n = 0;
    v.reveal = true;
}
void contacts_show(int contact) {
    app.view = VIEW_CONTACTS;
    v.group = G_ALL;
    cal_set_text(&v.search, "");
    open_one(contact);
    v.narrow_open = true;
    if (app.ui) ui_repaint(app.ui);
}
static int targets_now(int **ids) {
    if (v.marked.n) { *ids = v.marked.v; return v.marked.n; }
    static int one;
    one = v.open;
    *ids = &one;
    return v.open != 0;
}

typedef struct { float y; u32 letter; } Head; // a letter that stands over its names
enum { LETTER_W = 26 };
static float row_h(UI *ui) { return 15 + ui_line(ui, 20) + ui_line(ui, 17); } // the name, and what tells it from others
static int heads_build(UI *ui, Head **out, float **ys, float *height) {
    Head *h = arena_alloc(&ui->frame, (size_t)(v.ids.n + 2) * sizeof *h);
    float *y = arena_alloc(&ui->frame, (size_t)(v.ids.n + 1) * sizeof *y), at = 0;
    int n = 0;
    u32 last = 0;
    bool plain = v.search.n > 0;
    const float row = row_h(ui);
    for (int i = 0; i < v.ids.n; i++) {
        const u32 letter = v.letters.v[i];
        if (letter != last && !plain) {
            if (n) at += 6;
            h[n++] = (Head){at, letter};
            last = letter;
        }
        y[i] = at;
        at += row;
    }
    *out = h;
    *ys = y;
    *height = at + 12;
    return n;
}
static const char *head_text(UI *ui, u32 letter) {
    if (letter == '*') return tr("Favourites");
    char s[8] = "";
    s[utf8_put(s, letter)] = 0;
    return arena_printf(&ui->frame, "%s", s);
}
static void click_row(int id, int mods) {
    if (mods & MOD_CTRL) {
        if (!v.marked.n && v.open) vec_push(&v.marked, v.open);
        bool found = false;
        for (int i = 0; i < v.marked.n; i++) if (v.marked.v[i] == id) { vec_del(&v.marked, i); found = true; break; }
        if (!found) vec_push(&v.marked, id);
        v.from = id;
        if (v.marked.n == 1) open_one(v.marked.v[0]);
    } else if (mods & MOD_SHIFT && row_of(v.from) >= 0) {
        int a = row_of(v.from), b = row_of(id);
        v.marked.n = 0;
        for (int i = MAX(MIN(a, b), 0); i <= MAX(a, b); i++) vec_push(&v.marked, v.ids.v[i]);
    } else {
        open_one(id);
        v.reveal = false;
        v.narrow_open = true;
    }
}
static void person_row(UI *ui, Rect r, const Contact *c, int index, float indent) {
    const Theme *t = ui->t;
    Id id = ID("person%d-%d", c->id, index < v.favorites);
    Hit h = ui_hit(ui, id, r);
    bool on = v.marked.n ? is_marked(c->id) : v.open == c->id;
    Rect wash = inset(r, 8, 1);
    if (on) dl_rect(ui->d, wash, t->select, 8);
    else if (h.hover) dl_rect(ui->d, wash, t->hover, 8);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, wash, 8);
    Addr a = addr_of(c);
    float sx = r.x + 16 + indent;
    contact_stamp(rect(sx, r.y + r.h / 2 - 18, 30, 36), &a, c);
    const char *second = c->company && *c->company ? c->company : c->emails.n ? c->emails.v[0].value : c->phones.n ? c->phones.v[0].value : "";
    float x = sx + 44, w = r.x + r.w - 20 - x;
    ui_text(ui, rect(x, r.y + 7, w, ui_line(ui, 20)), T_BODY_MED, t->text, -1, name_of(c));
    ui_text(ui, rect(x, r.y + 7 + ui_line(ui, 20), w, ui_line(ui, 17)), T_SMALL, t->text2, -1, second);
    ui_access(ui, id, r, "listitem", name_of(c), second);
    if (v.open == c->id) ui_access_active(ui, 0, id);
    if (h.clicked) click_row(c->id, ui->mods);
    if (h.dragging && !ui_dragging(ui, "contact")) { // onto a group in the sidebar
        bool all = is_marked(c->id);
        ui_drag_begin(ui, "contact", all ? v.marked.v : &c->id, (size_t)(all ? v.marked.n : 1) * sizeof(int), name_of(c), all ? v.marked.n : 1);
    }
    if (h.double_clicked) contact_editor_open(c->id, NULL, NULL);
    if (h.right_clicked) {
        if (!is_marked(c->id)) open_one(c->id), v.reveal = false;
        v.menu_for = c->id;
        ui_menu_open(ui, fixed_id("person-menu"), ui->mx, ui->my);
    }
}
// The letters at the edge: press one, or slide along them
static void letters_view(UI *ui, Rect r, const Head *h, int n, Id list) {
    const Theme *t = ui->t;
    if (n < 4 || r.h < 160) return;
    float step = MIN(16, (r.h - 16) / (float)n), y0 = r.y + (r.h - step * (float)n) / 2;
    Id id = ID("letters");
    Rect area = rect(r.x, y0 - 4, r.w, step * (float)n + 8);
    Hit hit = ui_hit(ui, id, area);
    int at = hit.hover || hit.held ? CLAMP((int)((ui->my - y0) / step), 0, n - 1) : -1;
    if (hit.hover) ui_track(ui);
    if (hit.held && at >= 0) *ui_scroll_offset(ui, list) = h[at].y;
    for (int i = 0; i < n; i++) {
        Rect c = rect(r.x, y0 + (float)i * step, r.w, step);
        Color col = i == at ? t->text : t->text3;
        if (h[i].letter == '*') dl_icon(ui->d, IC_STAR, c.x + (c.w - 10) / 2, c.y + (step - 10) / 2, 10, col);
        else ui_text(ui, c, T_TINY, col, 0, head_text(ui, h[i].letter));
    }
    ui_access(ui, id, area, "slider", tr("Go to a letter"), NULL);
}
static void import_read(char **paths, int n, void *user) {
    (void)user;
    char err[256] = "";
    int good = 0;
    contacts_brought(NULL, 0);
    const char *before = act_last();
    act_group_begin();
    Buf bad = {0};
    for (int i = 0; i < n; i++) {
        *err = 0;
        if (contacts_bring(paths[i], err)) good++;
        else file_not_in(&bad, n, paths[i], err[0] ? err : tr("This is not a contacts file. Choose one that ends in .vcf, .csv or .ldif."));
    }
    char said[400];
    contacts_brought(said, sizeof said);
    act_group_end(said);
    if (app.ui && good && act_last() != before) toast_undo(); // else everybody was there already
    else if (app.ui && good) ui_toast(app.ui, said, NULL, NULL, NULL);
    if (app.ui && bad.n) { if (good) shell_error(bad.p); else ui_toast(app.ui, bad.p, NULL, NULL, NULL); }
    buf_free(&bad);
}
void contacts_bring_files(int account, char **paths, int n) { files_read_into(account, paths, n, import_read, NULL); }
static void ask_import(char **paths, int n, void *user) { if (files_given(n)) files_read(paths, n, import_read, user); }
static bool export_goes;
enum { EXPORT_KEY = 0x9a2 };
static void export_slow(void *user) { (void)user; if (export_goes && app.ui) ui_toast_progress(app.ui, EXPORT_KEY, tr("Exporting your contacts. This can take a while."), -1); }
static void exported(bool ok, const char *err, void *user) {
    (void)user;
    export_goes = false;
    if (!app.ui) return;
    ui_toast_progress(app.ui, EXPORT_KEY, NULL, 2); // what it said is over
    if (ok) ui_toast(app.ui, err[0] ? err : tr("Contacts exported"), NULL, NULL, NULL); // or what is missing
    else ui_toast(app.ui, err[0] ? err : tr("The file could not be written. Choose another folder."), NULL, NULL, NULL);
}
static void ask_export(const char *path, void *user) {
    (void)user;
    if (!path || !app.ui) return;
    if (!contacts_export_then(path, exported, NULL)) { ui_toast(app.ui, tr("Another export is still going on."), NULL, NULL, NULL); return; }
    export_goes = true;
    loop_timer(.6, export_slow, NULL);
    saving_watch();
}
static void list_bar(UI *ui, Rect r) {
    const Theme *t = ui->t;
    Rect c = rect(r.x + 16 + shell_lead(), r.y + (BAR_H - 32) / 2, r.w - 28 - shell_lead(), 32);
    Rect add = cut_right(&c, (app.sidebar_shown && shell_lead() == 0) || !contacts_kept() ? 0 : 36); // the sidebar has one while it shows
    if (add.w > 0 && ui_button(ui, ID("person-new"), add, IC_PLUS, NULL, BTN_PRIMARY)) contact_editor_open(0, NULL, NULL);
    if (add.w > 0) {
        ui_tooltip(ui, ID("person-new"), add, tr("New contact|c"));
        ui_access(ui, ID("person-new"), add, "button", tr("New contact"), NULL);
        cut_right(&c, 4);
    }
    Rect more = cut_right(&c, 32);
    if (ui_icon_button(ui, ID("people-more"), more, IC_MORE, tr("Import, export, duplicates"), 0)) ui_menu_open_rect(ui, ID("people-menu"), more);
    enum { M_IMPORT = 1, M_EXPORT, M_TWINS, M_SHARE };
    MenuItem items[24] = {{.label = tr("Find duplicates"), .icon = IC_PEOPLE, .id = M_TWINS}, {0}, {.label = tr("Import a file"), .icon = IC_DOWNLOAD, .id = M_IMPORT}, {.label = tr("Export as a file"), .icon = IC_UPLOAD, .id = M_EXPORT}};
    int n = 4, ours[16], books = 0;
    bool shared = false;
    for (int i = 0; i < book_count(); i++) {
        shared |= book_at(i)->shared;
        if (books < COUNT(ours) && may_share(SHARE_BOOK, book_at(i)->id)) ours[books++] = book_at(i)->id;
    }
    if (books) items[n++] = (MenuItem){0}, items[n++] = (MenuItem){.label = tr("Share"), .icon = IC_PEOPLE, .id = M_SHARE};
    const int top = n;
    if (books > 1) { // each account has one, and some have several
        items[n - 1].submenu = n, items[n - 1].submenu_n = books;
        for (int i = 0; i < books; i++) items[n++] = (MenuItem){.label = book_title(ours[i]), .id = M_SHARE + i};
    }
    const int got = ui_menu(ui, ID("people-menu"), items, top, false);
    if (got >= M_SHARE) share_open(SHARE_BOOK, ours[got - M_SHARE]);
    switch (got) {
    case M_IMPORT: portal_open_files(true, ask_import, NULL); break;
    case M_EXPORT: portal_save_file("contacts.vcf", ask_export, NULL); break;
    case M_TWINS: contacts_twins_open(); break;
    }
    // Whose names are shown: everybody, or one group
    const Contact *g = v.group > 0 ? contact_get(v.group) : NULL;
    const char *title = v.group == G_FAVORITES ? tr("Favourites") : g ? name_of(g) : tr("Contacts");
    TextStyle st = ui_type(ui, T_TITLE);
    float w = MIN(text_width_l(ui->d, st, title, (int)strlen(title)), c.w - 4);
    dl_label(ui->d, st, rect(c.x, c.y, w + 1, 32), -1, t->text, title, (int)strlen(title));
    ui_access(ui, ID("people-title"), rect(c.x, c.y, w, 32), "heading", title, NULL);
    if (shared && !v.group && w + 24 < c.w) shared_sign(c.x + w + 10, c.y + 9), ui_access_hint(ui, ID("people-title"), tr("Shared with others")), ui_tooltip(ui, ID("people-title"), rect(c.x, c.y, w + 26, 32), tr("Shared with others"));
}
static void write_group(int group) {
    Draft d = {0};
    int without = 0; // who does not get it is said, as in the composer (966)
    char who[200] = "", said[300];
    for (int i = 0; i < contact_count(); i++) {
        const Contact *k = contact_at(i);
        if (!contact_in_group(k->id, group)) continue;
        if (k->is_group || !k->emails.n) { if (!without++) snprintf(who, sizeof who, "%.150s", name_of(k)); continue; }
        Addr a = {xstrdup(name_of(k)), xstrdup(k->emails.v[0].value)};
        vec_push(&d.to, a);
    }
    compose_open(&d);
    if (without == 1) snprintf(said, sizeof said, tr("%s has no address, and does not get this letter."), who);
    else snprintf(said, sizeof said, tr("%d people of this group have no address, and do not get this letter."), without);
    if (without && app.ui) ui_toast(app.ui, said, NULL, NULL, NULL);
}
enum { G_M_RENAME = 1, G_M_DELETE, G_M_WRITE };
static void group_do(int got, int group) {
    switch (got) {
    case G_M_RENAME: contacts_ask_name(group); break;
    case G_M_WRITE: write_group(group); break;
    case G_M_DELETE: // the people in it stay
        contact_delete(group);
        if (v.group == group) v.group = G_ALL;
        toast_undo();
        break;
    }
}
static int group_items(MenuItem *m, int group) { // what can be done with one group
    int n = 0;
    const bool fixed = contact_readonly(contact_get(group));
    m[n++] = (MenuItem){.label = tr("Write to this group"), .icon = IC_COMPOSE, .id = G_M_WRITE};
    m[n++] = (MenuItem){.label = tr("Rename this group"), .icon = IC_LABEL, .id = G_M_RENAME, .disabled = fixed};
    m[n++] = (MenuItem){.label = tr("Delete this group"), .icon = IC_TRASH, .id = G_M_DELETE, .danger = true, .disabled = fixed};
    return n;
}
// ── In the sidebar: everybody, favourites, groups ───────────────
static bool group_row(UI *ui, float *y, Rect r, Icon ic, const char *name, int count, int group) {
    const Theme *t = ui->t;
    Rect row = rect(r.x + 8, *y, r.w - 16, 32);
    Id id = ID("group-row%d", group);
    Hit h = ui_hit(ui, id, row);
    bool on = v.group == group, over = group > 0 && ui_drag_over(ui, row, "contact");
    if (on || over) dl_rect(ui->d, row, t->select, 6);
    else if (h.hover) dl_rect(ui->d, row, t->hover, 6);
    if (over) ui_frame(ui, inset(row, 1, 1), 6, 1.5f);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, row, 6);
    dl_icon(ui->d, ic, row.x + 12, row.y + 8, 16, on ? t->text : t->text2);
    const char *num = count ? arena_printf(&ui->frame, "%d", count) : "";
    ui_text(ui, rect(row.x + 40, row.y, row.w - 84, row.h), on ? T_BODY_MED : T_BODY, t->text, -1, name);
    ui_text(ui, rect(row.x + row.w - 54, row.y, 42, row.h), T_SMALL, t->text2, 1, num);
    ui_access(ui, id, row, "treeitem", name, num);
    size_t n;
    const int *ids = group > 0 ? ui_drop(ui, row, "contact", &n) : NULL;
    if (ids) {
        name = arena_printf(&ui->frame, "%s", name); // saving the group replaces it, and its name with it
        int all = (int)(n / sizeof *ids), out = 0;
        for (int i = 0; i < all; i++) out += !contact_fits_group(ids[i], group);
        if (out < all) {
            act_group_begin();
            for (int i = 0; i < all; i++) contact_set_group(ids[i], group, true);
            act_group_end(arena_printf(&ui->frame, tr("Added to %s"), name));
            toast_undo();
        }
        if (out == all) ui_toast(ui, tr("Not added. A group holds only contacts of its own account."), NULL, NULL, NULL);
        else if (out) ui_toast(ui, arena_printf(&ui->frame, tr("Not added: %d. A group holds only contacts of its own account."), out), NULL, NULL, NULL);
    }
    if (h.clicked) v.group = group, v.marked.n = 0, v.narrow_open = false;
    *y += 32;
    return h.right_clicked;
}
static void groups_keys(UI *ui) { // the arrows walk the groups while one has the focus, as they walk the mailboxes
    const int n = 2 + v.groups.n;
    int at = -1, to;
    #define GROUP_AT(i) ID("group-row%d", (i) == 0 ? G_ALL : (i) == 1 ? G_FAVORITES : v.groups.v[(i) - 2])
    for (int i = 0; i < n; i++) if (ui_has_focus(ui, GROUP_AT(i))) at = i;
    if ((to = at) < 0) return;
    while (ui_key(ui, KEY_DOWN, 0)) to = MIN(to + 1, n - 1);
    while (ui_key(ui, KEY_UP, 0)) to = MAX(to - 1, 0);
    if (to != at) ui_focus(ui, GROUP_AT(to));
    #undef GROUP_AT
}
void contacts_sidebar(Rect r) {
    UI *ui = app.ui;
    static int menu_of;
    int menu = 0;
    all_update();
    groups_keys(ui);
    Scroll s = ui_scroll_begin(ui, ID("people-side"), r, 64 + 44 + (float)v.groups.n * 32 + 40);
    float y = r.y - *s.offset;
    group_row(ui, &y, r, IC_CONTACTS, tr("All contacts"), v.all.n, G_ALL);
    group_row(ui, &y, r, IC_STAR, tr("Favourites"), v.starred, G_FAVORITES);
    if (v.groups.n || contacts_kept()) ui_text(ui, rect(r.x + 20, y + 14, r.w - 40, 26), T_SMALL, ui->t->text2, -1, tr("Groups"));
    y += 44;
    for (int i = 0; i < v.groups.n; i++) {
        const int id = v.groups.v[i]; // a drop on the row replaces the group
        const Contact *g = contact_get(id);
        if (g && group_row(ui, &y, r, IC_PEOPLE, name_of(g), g->members.n, id)) menu = id;
    }
    if (contacts_kept() && ui_button(ui, ID("group-add"), rect(r.x + 8, y + 2, r.w - 16, 32), IC_PLUS, tr("New group"), BTN_QUIET | BTN_LEFT_ALIGN)) contacts_ask_name(0);
    ui_scroll_end(ui, &s);
    if (menu) menu_of = menu, ui_menu_open(ui, ID("group-row-menu"), ui->mx, ui->my);
    MenuItem m[4];
    int got = ui_menu(ui, ID("group-row-menu"), m, group_items(m, menu_of), false);
    if (got) group_do(got, menu_of);
}
static void list_view(UI *ui, Rect r) {
    const Theme *t = ui->t;
    dl_rect(ui->d, r, t->desk, 0);
    list_bar(ui, cut_top(&r, BAR_H));
    Rect sr = cut_top(&r, 44);
    Id sid = ID("people-search");
    if (v.focus_search) ui_focus(ui, sid), v.focus_search = false;
    Rect field = rect(sr.x + 16, sr.y + 2, sr.w - 28, 36);
    if (ui_field(ui, sid, field, &v.search, (FieldOpt){.placeholder = tr("Search"), .icon = IC_SEARCH, .clearable = true}) & FIELD_ENTER && v.ids.n) open_one(v.ids.v[0]), v.narrow_open = true;
    ui_access(ui, sid, field, "text", tr("Search contacts"), v.search.p);
    list_update();
    if (!v.ids.n) {
        if (v.search.n) ui_empty(ui, r, IC_SEARCH, tr("Nobody found"), tr("Try part of a name, an address or a number."));
        else if (v.group) ui_empty(ui, r, IC_PEOPLE, tr("Nobody here yet"), tr("Open a contact and add it with the star or the group button."));
        else if (!contacts_kept()) ui_empty(ui, r, IC_CONTACTS, tr("No contacts"), tr("Your mail server keeps no contacts."));
        else ui_empty(ui, r, IC_CONTACTS, tr("No contacts yet"), tr("Add someone with the plus button, or import a .vcf, .csv or .ldif file."));
        return;
    }
    Head *heads;
    float *ys, height;
    int nh = heads_build(ui, &heads, &ys, &height);
    Id list = ID("people-list");
    if (v.reveal) {
        int at = row_of(v.open);
        if (at >= 0) ui_scroll_to(ui, list, ys[at] - 8, row_h(ui) + 16);
        v.reveal = false;
    }
    Scroll s = ui_scroll_begin(ui, list, r, height);
    float off = *s.offset;
    for (int i = 0; i < v.ids.n; i++) {
        float y = r.y - off + ys[i];
        if (y > r.y + r.h) break;
        const Contact *c = contact_get(v.ids.v[i]);
        if (y + row_h(ui) >= r.y && c) person_row(ui, rect(r.x, y, r.w - 14, row_h(ui)), c, i, v.search.n ? 0 : LETTER_W);
    }
    // A letter stands beside its first name, and goes along down to the last
    for (int i = 0; i < nh; i++) {
        float y = r.y - off + heads[i].y, end = (i + 1 < nh ? r.y - off + heads[i + 1].y - 6 : r.y - off + height - 12) - row_h(ui);
        y = CLAMP(r.y, y, MAX(y, end));
        if (y > r.y + r.h || y + row_h(ui) < r.y) continue;
        if (heads[i].letter == '*') dl_icon(ui->d, IC_STAR, r.x + 17, y + 18, 14, t->text2);
        else ui_text(ui, rect(r.x + 16, y, LETTER_W - 4, row_h(ui)), T_BODY_MED, t->text2, -1, head_text(ui, heads[i].letter));
    }
    ui_scroll_end(ui, &s);
    if (!v.search.n && height > r.h) letters_view(ui, rect(r.x + r.w - 28, r.y, 18, r.h), heads, nh, list);
}

// ── One person ──────────────────────────────────────────────────
typedef struct { UI *ui; Rect r; float y; float label_w; bool above; } Sheet; // above: no room for the two side by side, the labels stand over the values
enum { ACT_NONE, ACT_MAIN, ACT_SIDE };

// A labelled line whose value can be used: written to, called, opened, copied
static int value_row(Sheet *s, Id id, const char *label, const char *value, Icon side, const char *tip, const char *side_tip) {
    UI *ui = s->ui;
    const Theme *t = ui->t;
    TextStyle st = ui_type(ui, T_BODY);
    int out = ACT_NONE, n = (int)strlen(value);
    const float side_w = s->above ? 0 : s->label_w, top = s->above ? ui_line(ui, 18) : 0;
    float vx = s->r.x + side_w, vw = s->r.w - side_w - 72, h = top + dl_paragraph(NULL, st, rect(0, 0, vw, 0), 20, 4, 0, value, n);
    Rect r = rect(s->r.x - 8, s->y, s->r.w + 16, h + 12);
    Hit hit = ui_hit(ui, id, r);
    if (hit.hover) dl_rect(ui->d, r, t->hover, 6);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 6);
    if (tip && hit.hover) ui_cursor(ui, CUR_POINTER);
    if (s->above) ui_text(ui, rect(s->r.x, s->y + 6, s->r.w - 72, top), T_SMALL, t->text2, -1, label);
    else ui_text(ui, rect(s->r.x, s->y + 6, s->label_w - 12, ui_line(ui, 20)), T_BODY, t->text2, -1, label);
    dl_paragraph(ui->d, st, rect(vx, s->y + 6 + top, vw, h - top), 20, 4, t->text, value, n);
    if (tip) ui_tooltip(ui, id, rect(vx, s->y, vw, h + 12), tip);
    ui_access(ui, id, r, tip ? "link" : "label", value, label);
    if (hit.clicked && tip) out = ACT_MAIN;
    if (hit.hover || ui_has_focus(ui, id) || ui_focus_within(ui, r)) {
        float x = r.x + r.w - 34;
        ui_push_id(ui, id);
        if (ui_icon_button(ui, ID("copy"), rect(x, s->y + (h + 12 - 28) / 2, 28, 28), IC_COPY, tr("Copy"), BTN_SMALL)) copy_text(value);
        if (side && ui_icon_button(ui, ID("side"), rect(x - 30, s->y + (h + 12 - 28) / 2, 28, 28), side, side_tip, BTN_SMALL)) out = ACT_SIDE;
        ui_pop_id(ui);
    }
    s->y += h + 12;
    return out;
}
static void rule(Sheet *s) {
    s->y += 14;
    dl_rect(s->ui->d, rect(s->r.x, s->y, s->r.w, 1), s->ui->t->line, 0);
    s->y += 15;
}
static void heading(Sheet *s, const char *text) {
    ui_text(s->ui, rect(s->r.x, s->y, s->r.w, 28), T_BODY_MED, s->ui->t->text, -1, text);
    s->y += 32;
}
static List mail_with(UI *ui, const Contact *c) {
    if (!c->emails.n) return (List){0};
    Buf q = {0};
    for (int i = 0; i < c->emails.n && i < 3; i++) buf_fmt(&q, "%sfrom:%s OR to:%s", i ? " OR " : "", c->emails.v[i].value, c->emails.v[i].value);
    Query query = {.box = SMART_ALL_MAIL, .threads = true, .search = arena_strndup(&ui->frame, q.p, q.n)};
    buf_free(&q);
    return mail_list(&query);
}
static void mail_part(Sheet *s, const Contact *c, List l) {
    UI *ui = s->ui;
    const Theme *t = ui->t;
    if (!l.n) return;
    rule(s);
    heading(s, tr("Letters"));
    for (int i = 0; i < l.n && i < 5; i++) {
        Thread *th = thread_get(l.v[i]);
        Email *e = th && th->emails.n ? email_get(th->emails.v[th->emails.n - 1]) : NULL;
        bool twice = false; // from one of our accounts to another: it is the same letter
        for (int k = 0; k < i && e && e->message_id; k++) {
            const Thread *o = thread_get(l.v[k]);
            const Email *was = o && o->emails.n ? email_get(o->emails.v[o->emails.n - 1]) : NULL;
            twice |= was && str_eq(was->message_id, e->message_id);
        }
        if (!e || twice) continue;
        Rect r = rect(s->r.x - 8, s->y, s->r.w + 16, 34);
        Id id = ID("letter%d", th->id);
        Hit h = ui_hit(ui, id, r);
        if (h.hover) dl_rect(ui->d, r, t->hover, 6);
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 6);
        char when[48];
        time_short(when, sizeof when, e->date);
        const char *subject = e->subject && *e->subject ? e->subject : tr("No subject");
        bool unread = !(th->flags & F_SEEN);
        TextStyle st = unread ? medium(ui, T_BODY) : ui_type(ui, T_BODY), small = ui_type(ui, T_SMALL);
        float ww = text_width_l(ui->d, small, when, (int)strlen(when)), w = text_width_l(ui->d, st, subject, (int)strlen(subject)), room = r.w - 16 - ww - 16;
        dl_label(ui->d, st, rect(r.x + 8, r.y, MIN(w + 1, room), r.h), -1, t->text, subject, (int)strlen(subject));
        if (e->preview && w + 60 < room) dl_label(ui->d, ui_type(ui, T_BODY), rect(r.x + 8 + w + 10, r.y, room - w - 10, r.h), -1, t->text3, e->preview, (int)strlen(e->preview));
        dl_label(ui->d, small, rect(r.x + r.w - ww - 8, r.y, ww + 4, r.h), -1, t->text2, when, (int)strlen(when));
        ui_access(ui, id, r, "link", subject, when);
        if (h.clicked) app.view = VIEW_MAIL, open_thread(th->id);
        s->y += 35;
    }
    const char *all = tr("See all letters");
    if (ui_button(ui, ID("letters-all"), rect(s->r.x - 10, s->y + 2, ui_button_width(ui, IC_NONE, all, BTN_QUIET | BTN_SMALL), 30), IC_NONE, all, BTN_QUIET | BTN_SMALL)) see_all_mail(c->emails.v[0].value);
    s->y += 32;
}
static void events_part(Sheet *s, const Contact *c) {
    UI *ui = s->ui;
    const Theme *t = ui->t;
    Item *it;
    Day now = today();
    i64 now_t = time(NULL);
    int n = items_between(now, now + 90, &it), k = 0, next[4];
    const char *when[4];
    TextStyle st = ui_type(ui, T_BODY);
    float ww = s->label_w + 32; // the times stand in a column that holds the longest; the titles give way
    for (int i = 0; i < n && k < COUNT(next); i++) {
        bool with = false;
        for (int g = 0; g < it[i].e->guests.n; g++)
            for (int m = 0; m < c->emails.n; m++) with |= str_ieq(it[i].e->guests.v[g].email, c->emails.v[m].value);
        if (!with || it[i].end <= now_t || event_look(it[i].e) == LOOK_DECLINED) continue;
        char day[64], at[16];
        day_text(day, sizeof day, it[i].span.first, true);
        clock_text(at, sizeof at, it[i].span.from);
        when[k] = arena_printf(&ui->frame, it[i].span.all_day ? "%s" : "%s, %s", day, at);
        ww = MAX(ww, ceilf(text_width_l(ui->d, st, when[k], (int)strlen(when[k]))) + 4);
        next[k++] = i;
    }
    if (k) rule(s), heading(s, tr("Coming up together"));
    for (int m = 0; m < k; m++) {
        const Item *e = &it[next[m]];
        Rect r = rect(s->r.x - 8, s->y, s->r.w + 16, 34);
        Id id = ID("together%d", next[m]);
        Hit h = ui_hit(ui, id, r);
        if (h.hover) dl_rect(ui->d, r, cal_wash(e->e, 1), 6);
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 6);
        ui_text(ui, rect(r.x + 8, r.y, ww, r.h), T_BODY, t->text2, -1, when[m]);
        label_struck(ui, medium(ui, T_BODY), rect(r.x + ww + 16, r.y, r.w - ww - 24, r.h), cal_pen(e->e, h.hover ? 1 : 0), event_title(e->e), false);
        ui_access(ui, id, r, "link", event_title(e->e), when[m]);
        if (h.clicked) calendar_show(e->start), cal_choose(e);
        s->y += 35;
    }
}
static void toggle_favorite(const Contact *c) {
    if (contacts_only_read(&c->id, 1)) return;
    Contact *n = contact_copy(c);
    n->favorite = !n->favorite;
    contact_save(n);
    contact_free(n);
}
static void sheet_fit(Sheet *s, const Contact *c) { // as wide a column of labels as they need, unless an address has to be broken for that
    UI *ui = s->ui;
    TextStyle st = ui_type(ui, T_BODY);
    float label = 0, value = 0;
    #define SEE(m, text) if (text) m = MAX(m, text_width_l(ui->d, st, text, -1))
    for (int i = 0; i < c->emails.n; i++) { SEE(label, contact_label(c->emails.v[i].label, "Address")); SEE(value, c->emails.v[i].value); }
    for (int i = 0; i < c->phones.n; i++) { SEE(label, contact_label(c->phones.v[i].label, "Phone")); SEE(value, c->phones.v[i].value); }
    for (int i = 0; i < c->addresses.n; i++) SEE(label, contact_label(c->addresses.v[i].label, "Lives at"));
    for (int i = 0; i < c->links.n; i++) SEE(label, contact_label(c->links.v[i].label, "Web page"));
    if (c->birthday) SEE(label, tr("Birthday"));
    if (c->notes && *c->notes) SEE(label, tr("Notes"));
    SEE(label, tr("Groups"));
    #undef SEE
    const float want = MAX(s->label_w, ceilf(label) + 14);
    s->above = want > MAX(s->label_w, s->r.w * .4f) || value > s->r.w - want - 72;
    if (!s->above) s->label_w = want;
}
static void fields_part(Sheet *s, const Contact *c) {
    UI *ui = s->ui;
    for (int i = 0; i < c->emails.n; i++) {
        int act = value_row(s, ID("email%d", i), contact_label(c->emails.v[i].label, "Address"), c->emails.v[i].value, IC_SEARCH, tr("Write a letter"), tr("See all letters"));
        if (act == ACT_MAIN) write_to(name_of(c), c->emails.v[i].value);
        else if (act == ACT_SIDE) see_all_mail(c->emails.v[i].value);
    }
    for (int i = 0; i < c->phones.n; i++)
        if (value_row(s, ID("phone%d", i), contact_label(c->phones.v[i].label, "Phone"), c->phones.v[i].value, IC_NONE, tr("Call"), NULL)) call_phone(c->phones.v[i].value);
    for (int i = 0; i < c->addresses.n; i++) value_row(s, ID("addr%d", i), contact_label(c->addresses.v[i].label, "Lives at"), c->addresses.v[i].value, IC_NONE, NULL, NULL);
    for (int i = 0; i < c->links.n; i++)
        if (value_row(s, ID("link%d", i), contact_label(c->links.v[i].label, "Web page"), c->links.v[i].value, IC_NONE, tr("Open the link"), NULL)) open_uri(c->links.v[i].value, NULL);
    if (c->birthday) {
        char text[64], line[128];
        int y, m, d;
        day_split(today(), &y, &m, &d);
        birthday_text(c->birthday, text, sizeof text);
        int days = birthday_days(c->birthday, y, m, d), age = birthday_age(c->birthday, y, m, d) + (days > 0);
        if (days == 0 && age > 0) snprintf(line, sizeof line, tr("%s, %d today"), text, age);
        else if (days == 0) snprintf(line, sizeof line, tr("%s, today"), text);
        else if (days == 1 && age > 0) snprintf(line, sizeof line, tr("%s, turns %d tomorrow"), text, age);
        else if (days == 1) snprintf(line, sizeof line, tr("%s, tomorrow"), text);
        else if (days <= 60 && age > 0) snprintf(line, sizeof line, tr("%s, turns %d in %d days"), text, age, days);
        else if (days <= 60) snprintf(line, sizeof line, tr("%s, in %d days"), text, days);
        else snprintf(line, sizeof line, "%s", text);
        value_row(s, ID("birthday"), tr("Birthday"), line, IC_NONE, NULL, NULL);
    }
    // Groups, by name
    Buf g = {0};
    all_update();
    for (int i = 0; i < v.groups.n; i++) {
        const Contact *k = contact_get(v.groups.v[i]);
        if (k && contact_in_group(c->id, k->id)) buf_fmt(&g, "%s%s", g.n ? ", " : "", name_of(k));
    }
    if (g.n) {
        const char *text = arena_strndup(&ui->frame, g.p, g.n);
        if (value_row(s, ID("groups"), tr("Groups"), text, IC_NONE, tr("Change groups"), NULL)) ui_menu_open(ui, fixed_id("sheet-groups"), ui->mx, ui->my);
    }
    buf_free(&g);
    if (c->notes && *c->notes) value_row(s, ID("notes"), tr("Notes"), c->notes, IC_NONE, NULL, NULL);
}
static void person_menu(UI *ui, Id owner, const Contact *c) {
    enum { M_EDIT = 1, M_WRITE, M_MAIL, M_FAV, M_COPY, M_BLOCK, M_DELETE, M_MERGE, M_EVENT, M_NEWGROUP, M_GROUP = 100 };
    if (!ui_menu_is_open(ui, owner)) return;
    MenuItem *m = arena_alloc(&ui->frame, (size_t)(contact_count() + 16) * sizeof *m);
    const char *email = c->emails.n ? c->emails.v[0].value : NULL;
    int n = 0, many = v.marked.n > 1 ? v.marked.n : 1, groups = -1;
    const bool fixed = many == 1 && contact_readonly(c);
    if (many == 1) {
        m[n++] = (MenuItem){.label = tr("Write a letter"), .icon = IC_COMPOSE, .id = M_WRITE, .disabled = !email};
        m[n++] = (MenuItem){.label = tr("See all letters"), .icon = IC_SEARCH, .id = M_MAIL, .disabled = !email};
        m[n++] = (MenuItem){.label = tr("New event with them"), .icon = IC_CALENDAR, .id = M_EVENT, .disabled = !email};
        m[n++] = (MenuItem){0};
        m[n++] = (MenuItem){.label = tr("Edit"), .icon = IC_COMPOSE, .id = M_EDIT, .shortcut = "e", .disabled = fixed};
        m[n++] = (MenuItem){.label = tr(c->favorite ? "Remove from favourites" : "Add to favourites"), .icon = c->favorite ? IC_STAR_FILL : IC_STAR, .id = M_FAV, .disabled = fixed};
        groups = n;
        m[n++] = (MenuItem){.label = tr("Groups"), .icon = IC_PEOPLE, .disabled = fixed};
        m[n++] = (MenuItem){.label = tr("Copy as text"), .icon = IC_COPY, .id = M_COPY};
        m[n++] = (MenuItem){0};
        if (email) m[n++] = (MenuItem){.label = tr(is_blocked(email) ? "Unblock" : "Block"), .icon = IC_BLOCK, .id = M_BLOCK};
    } else m[n++] = (MenuItem){.label = arena_printf(&ui->frame, tr("Merge %d into one"), many), .icon = IC_PEOPLE, .id = M_MERGE};
    m[n++] = (MenuItem){.label = many > 1 ? arena_printf(&ui->frame, tr("Delete %d contacts"), many) : tr("Delete"), .icon = IC_TRASH, .id = M_DELETE, .danger = true, .shortcut = "delete", .disabled = fixed};
    if (fixed) m[n++] = (MenuItem){0}, m[n++] = (MenuItem){.label = arena_printf(&ui->frame, tr("%s lets you only read these contacts."), sharer_name(account_get(c->account)))};
    if (groups >= 0 && !fixed) {
        int k = n;
        for (int i = 0; i < contact_count(); i++) {
            const Contact *g = contact_at(i);
            if (g->is_group && contact_fits_group(c->id, g->id)) m[k++] = (MenuItem){.label = name_of(g), .id = M_GROUP + g->id, .checked = contact_in_group(c->id, g->id)};
        }
        m[k++] = (MenuItem){.label = tr("New group"), .icon = IC_PLUS, .id = M_NEWGROUP};
        m[groups].submenu = n;
        m[groups].submenu_n = k - n;
    }
    int got = ui_menu(ui, owner, m, n, false), *ids;
    if (got >= M_GROUP) contact_set_group(c->id, got - M_GROUP, !contact_in_group(c->id, got - M_GROUP));
    switch (got) {
    case M_EDIT: contact_editor_open(c->id, NULL, NULL); break;
    case M_WRITE: write_to(name_of(c), email); break;
    case M_MAIL: see_all_mail(email); break;
    case M_FAV: toggle_favorite(c); break;
    case M_NEWGROUP: contacts_ask_name_with(c->id); break;
    case M_BLOCK: act_block(email, !is_blocked(email)); toast_undo(); break;
    case M_MERGE: contacts_merge(v.marked.v, v.marked.n); break;
    case M_DELETE: { int k = targets_now(&ids); contacts_delete(ids, k); break; }
    case M_EVENT: {
        CalEvent e = {.title = arena_printf(&ui->frame, tr("With %s"), name_of(c)), .busy = true, .calendar = cal_default()};
        CalEvent *copy = event_copy(&e);
        Guest g = {.name = xstrdup(name_of(c)), .email = xstrdup(email)};
        vec_push(&copy->guests, g);
        vec_push(&copy->alarms, 10);
        Said none = {0};
        Span s = said_span(&none, NULL);
        span_times(s, false, NULL, &copy->start, &copy->end);
        event_editor_open(copy, copy->start, copy->end);
        event_free(copy);
        break;
    }
    case M_COPY: {
        Buf b = {0};
        buf_fmt(&b, "%s\n", name_of(c));
        if (c->company && *c->company) buf_fmt(&b, "%s\n", c->company);
        for (int i = 0; i < c->emails.n; i++) buf_fmt(&b, "%s\n", c->emails.v[i].value);
        for (int i = 0; i < c->phones.n; i++) buf_fmt(&b, "%s\n", c->phones.v[i].value);
        for (int i = 0; i < c->addresses.n; i++) buf_fmt(&b, "%s\n", c->addresses.v[i].value);
        copy_text(b.p);
        buf_free(&b);
        break;
    }
    }
}
static void many_view(UI *ui, Rect r) {
    const Theme *t = ui->t;
    // A small pile of the stamps that were chosen
    float x = r.x + 32, y = r.y + 40;
    int n = MIN(v.marked.n, 6);
    for (int i = 0; i < n; i++) {
        const Contact *c = contact_get(v.marked.v[i]);
        if (!c) continue;
        Addr a = addr_of(c);
        contact_stamp(rect(x + (float)i * 58, y, 50, 60), &a, c);
    }
    ui_textf(ui, rect(x, y + 80, r.w - 64, 32), T_TITLE, t->text, -1, tr("%d selected"), v.marked.n);
    ui_access(ui, ID("people-chosen"), rect(x, y + 80, r.w - 64, 32), "status", arena_printf(&ui->frame, tr("%d selected"), v.marked.n), NULL);
    float w = ui_button_width(ui, IC_PEOPLE, tr("Merge into one"), BTN_PRIMARY);
    if (ui_button(ui, ID("many-merge"), rect(x, y + 128, w, 36), IC_PEOPLE, tr("Merge into one"), BTN_PRIMARY)) contacts_merge(v.marked.v, v.marked.n);
    float w2 = ui_button_width(ui, IC_COMPOSE, tr("Write to them"), BTN_PLAIN);
    if (ui_button(ui, ID("many-write"), rect(x + w + 8, y + 128, w2, 36), IC_COMPOSE, tr("Write to them"), BTN_PLAIN)) {
        Draft d = {0};
        for (int i = 0; i < v.marked.n; i++) {
            const Contact *c = contact_get(v.marked.v[i]);
            if (!c || !c->emails.n) continue;
            Addr a = {xstrdup(name_of(c)), xstrdup(c->emails.v[0].value)};
            vec_push(&d.to, a);
        }
        compose_open(&d);
    }
    if (ui_icon_button(ui, ID("many-delete"), rect(x + w + w2 + 16, y + 128, 36, 36), IC_TRASH, tr("Delete|delete"), 0)) contacts_delete(v.marked.v, v.marked.n);
}
static void sheet_view(UI *ui, Rect r, bool single) {
    const Theme *t = ui->t;
    dl_rect(ui->d, r, t->desk, 0);
    Rect bar = cut_top(&r, BAR_H);
    float edge = single ? 0 : 16;
    Rect sheet = rect(r.x + (single ? 0 : 4), r.y, r.w - edge - (single ? 0 : 4), r.h - edge);
    const Contact *c = contact_get(v.open);
    if (v.marked.n > 1) c = NULL;
    // The bar: what can be done with this person
    Rect b = rect(bar.x + (single ? 12 + shell_lead() : 4), bar.y + (BAR_H - 32) / 2, bar.w - (single ? 24 + shell_lead() : 20), 32);
    if (single) {
        if (ui_icon_button(ui, ID("sheet-back"), cut_left(&b, 32), IC_ARROW_LEFT, tr("Back to the list|esc"), 0)) v.narrow_open = false;
        cut_left(&b, 4);
    }
    if (c) {
        const int off = contact_readonly(c) ? BTN_DISABLED : 0;
        if (ui_button(ui, ID("sheet-edit"), cut_left(&b, ui_button_width(ui, IC_COMPOSE, tr("Edit"), BTN_QUIET)), IC_COMPOSE, tr("Edit"), BTN_QUIET | off)) contact_editor_open(c->id, NULL, NULL);
        if (ui_icon_button(ui, ID("sheet-star"), cut_left(&b, 32), c->favorite ? IC_STAR_FILL : IC_STAR, tr(c->favorite ? "Remove from favourites" : "Add to favourites"), (c->favorite ? BTN_ON : 0) | off)) toggle_favorite(c);
        c = contact_get(v.open);
        Rect gr = cut_left(&b, 32);
        if (ui_icon_button(ui, ID("sheet-group"), gr, IC_PEOPLE, tr("Groups"), off)) ui_menu_open_rect(ui, fixed_id("sheet-groups"), gr);
        if (ui_icon_button(ui, ID("sheet-delete"), cut_left(&b, 32), IC_TRASH, tr("Delete|delete"), off)) contacts_delete(&v.open, 1);
        Rect more = cut_left(&b, 32);
        if (ui_icon_button(ui, ID("sheet-more"), more, IC_MORE, tr("More"), 0)) ui_menu_open_rect(ui, ID("sheet-menu"), more);
        c = contact_get(v.open);
        if (c) person_menu(ui, ID("sheet-menu"), c);
        c = contact_get(v.open); // each of these may have changed the contact, and then it is another object
        if (c) contacts_group_menu(ui, fixed_id("sheet-groups"), c->id);
        c = contact_get(v.open);
    }
    dl_rect(ui->d, sheet, t->sheet, edge > 0 ? 10 : 0);
    dl_border(ui->d, sheet, t->line, edge > 0 ? 10 : 0, 1);
    if (v.marked.n > 1) { many_view(ui, sheet); return; }
    if (!c) {
        ui_empty(ui, sheet, IC_PERSON, tr("No contact open"), tr("Choose someone to see their addresses, letters and plans with you."));
        return;
    }
    static float height;
    static int height_of;
    ui_push_clip(ui, sheet, edge > 0 ? 10 : 0);
    Id sid = ID("sheet-scroll%d", c->id);
    Scroll sc = ui_scroll_begin(ui, sid, sheet, height_of == c->id ? height : 0);
    float pad = sheet.w < 520 ? 20 : 32, w = MIN(sheet.w - 2 * pad, 720);
    Sheet s = {ui, rect(sheet.x + pad, sheet.y, w, sheet.h), sheet.y + pad - *sc.offset, sheet.w < 520 ? 92 : 128};
    float top = s.y;

    // Addressed like an envelope, the stamp in the corner. It carries no postmark:
    // a person is not a letter that has arrived
    float sw = sheet.w < 520 ? 80 : 116, sh = sw * 1.2f;
    List l = mail_with(ui, c);
    Addr a = addr_of(c);
    contact_stamp(rect(s.r.x + w - sw, s.y, sw, sh), &a, c);
    float tw = w - sw - 24;
    TextStyle big = ui_type(ui, sheet.w < 520 ? T_TITLE : T_HERO);
    const char *name = name_of(c);
    float nh = dl_paragraph(ui->d, big, rect(s.r.x, s.y - 2, tw, 0), big.size * 1.25f, 3, t->text, name, (int)strlen(name));
    ui_access(ui, ID("sheet-name"), rect(s.r.x, s.y, tw, nh), "heading", name, NULL);
    float y = s.y + nh + 4;
    Buf line = {0};
    if (c->title && *c->title) buf_str(&line, c->title);
    if (c->company && *c->company) buf_fmt(&line, "%s%s", line.n ? ", " : "", c->company);
    if (line.n) ui_text(ui, rect(s.r.x, y, tw, 22), T_READ, t->text2, -1, arena_strndup(&ui->frame, line.p, line.n)), y += 24;
    buf_free(&line);
    if (c->nickname && *c->nickname) ui_textf(ui, rect(s.r.x, y, tw, 20), T_BODY, t->text2, -1, tr("called %s"), c->nickname), y += 22;
    const char *email = c->emails.n ? c->emails.v[0].value : NULL;
    if (email && is_blocked(email)) ui_text(ui, rect(s.r.x, y, tw, 20), T_BODY, t->danger, -1, tr("Blocked: letters go to spam")), y += 22;
    // What one does with an address: write to it
    float by = MAX(y + 14, top + sh - 36), bx = s.r.x;
    if (email) {
        float bw = ui_button_width(ui, IC_COMPOSE, tr("Write"), BTN_PRIMARY);
        if (ui_button(ui, ID("sheet-write"), rect(bx, by, bw, 36), IC_COMPOSE, tr("Write"), BTN_PRIMARY)) write_to(name, email);
        bx += bw + 8;
    }
    if (c->phones.n) {
        float bw = ui_button_width(ui, IC_NONE, tr("Call"), BTN_PLAIN);
        if (ui_button(ui, ID("sheet-call"), rect(bx, by, bw, 36), IC_NONE, tr("Call"), BTN_PLAIN)) call_phone(c->phones.v[0].value);
    }
    s.y = MAX(by + (email || c->phones.n ? 36 : 0), top + sh);
    rule(&s);
    s.y -= 4;
    if (!c->emails.n && !c->phones.n) {
        ui_text(ui, rect(s.r.x, s.y, s.r.w, 28), T_BODY, t->text2, -1, tr("No address or number yet."));
        const char *add = tr("Add one");
        if (!contact_readonly(c) && ui_button(ui, ID("sheet-add"), rect(s.r.x - 10, s.y + 30, ui_button_width(ui, IC_PLUS, add, BTN_QUIET | BTN_SMALL), 30), IC_PLUS, add, BTN_QUIET | BTN_SMALL)) contact_editor_open(c->id, NULL, NULL);
        s.y += 68;
    }
    sheet_fit(&s, c);
    fields_part(&s, c);
    s.y += 4;
    c = contact_get(v.open);
    if (c) {
        events_part(&s, c);
        mail_part(&s, c, l);
    }
    float used = s.y + pad - top;
    used += pad;
    if (fabsf(used - height) > .5f || height_of != v.open) height = used, height_of = v.open, ui_repaint(ui);
    ui_scroll_end(ui, &sc);
    ui_pop_clip(ui);
}

// ── Keys ────────────────────────────────────────────────────────
static void move_open(int by) {
    if (!v.ids.n) return;
    if (app.ui) ui_focus(app.ui, 0); // the keys are about the list now, whatever Tab had come to
    int at = row_of(v.open);
    open_one(v.ids.v[at < 0 ? 0 : CLAMP(at + by, 0, v.ids.n - 1)]);
}
static void keys_run(UI *ui) {
    if (letter_in_front()) return;
    if (ui_typing(ui)) {
        if (ui_has_focus(ui, ID("people-search")) && ui_key(ui, KEY_DOWN, 0)) ui_focus(ui, 0), move_open(v.open ? 0 : 1);
        return;
    }
    if (ui_shortcut(ui, "/")) v.focus_search = true;
    if (ui_shortcut(ui, "c")) contact_editor_open(0, NULL, NULL);
    if (ui_key(ui, KEY_DOWN, 0) || ui_shortcut(ui, "j")) move_open(1);
    if (ui_key(ui, KEY_UP, 0) || ui_shortcut(ui, "k")) move_open(-1);
    if (ui_key(ui, KEY_HOME, 0) && v.ids.n) open_one(v.ids.v[0]);
    if (ui_key(ui, KEY_END, 0) && v.ids.n) open_one(v.ids.v[v.ids.n - 1]);
    if (ui_key(ui, KEY_ENTER, 0) && v.open) v.narrow_open = true;
    if (ui_key(ui, 'a', MOD_CTRL)) { v.marked.n = 0; for (int i = 0; i < v.ids.n; i++) vec_push(&v.marked, v.ids.v[i]); }
    if ((v.narrow_open || v.marked.n) && ui_key(ui, KEY_ESC, 0)) v.narrow_open = false, v.marked.n = 0;
    if (ui_shortcut(ui, "e") && v.open) contact_editor_open(v.open, NULL, NULL);
    int *ids, n = 0;
    if ((ui_key(ui, KEY_DELETE, 0) || ui_key(ui, KEY_BACKSPACE, 0)) && (n = targets_now(&ids))) contacts_delete(ids, n);
}
bool contacts_command(Cmd c) {
    int *ids, n;
    switch (c) {
    case CMD_SEARCH: v.focus_search = true; v.narrow_open = false; return true;
    case CMD_NEXT: move_open(1); return true;
    case CMD_PREV: move_open(-1); return true;
    case CMD_TRASH: if ((n = targets_now(&ids))) contacts_delete(ids, n); return true;
    case CMD_REPLY: {
        const Contact *p = contact_get(v.open);
        if (p && p->emails.n) write_to(name_of(p), p->emails.v[0].value);
        return true;
    }
    default: return false;
    }
}

// ── The view ────────────────────────────────────────────────────
static void take_files(UI *ui, Rect r) {
    size_t n;
    const char *uris = ui_drop(ui, r, "text/uri-list", &n);
    if (!uris) return;
    char **paths;
    int k = uri_list_paths(uris, n, &paths);
    ask_import(paths, k, NULL);
    for (int i = 0; i < k; i++) free(paths[i]);
    free(paths);
}
void view_contacts(Rect r) {
    UI *ui = app.ui;
    Rect whole = r;
    list_update();
    if (!v.open && v.ids.n) v.open = v.ids.v[0], v.from = v.open; // a book opens at its first page
    keys_run(ui);
    bool single = r.w < 680;
    if (single) {
        if (v.narrow_open) sheet_view(ui, r, true);
        else list_view(ui, r);
    } else {
        Rect left = cut_left(&r, CLAMP((float)cfg.list_w, 260, r.w * .42f));
        list_view(ui, left);
        sheet_view(ui, r, false);
    }
    const Contact *c = contact_get(v.menu_for);
    if (c) person_menu(ui, fixed_id("person-menu"), c);
    if (ui_drag_over(ui, whole, "text/uri-list")) ui_frame(ui, inset(whole, 4, 4), 10, 2);
    take_files(ui, whole);
}
