// Shortcuts: all of them, changed by pressing the new keys.
#include "app/prefs.h"

static struct {
    Cmd cmd;            // waits for new keys
    char combo[32];     // so far
    double last;        // when the last key came: a short pause ends a sequence
    bool conflict;      // taken by another command: asked before it moves
    Cmd taken;
} ks;

void keys_leave(void) { ks.cmd = CMD_NONE; }

// ── Reading keys ────────────────────────────────────────────────
static const char *key_name(int key) {
    static const struct { int key; const char *name; } names[] = {
        {KEY_ENTER, "enter"}, {KEY_TAB, "tab"}, {KEY_SPACE, "space"}, {KEY_BACKSPACE, "backspace"}, {KEY_DELETE, "delete"}, {KEY_INSERT, "insert"},
        {KEY_UP, "up"}, {KEY_DOWN, "down"}, {KEY_LEFT, "left"}, {KEY_RIGHT, "right"}, {KEY_HOME, "home"}, {KEY_END, "end"}, {KEY_PGUP, "pgup"},
        {KEY_PGDN, "pgdn"}, {KEY_MENU, "menu"}, {'+', "plus"}};
    for (int i = 0; i < COUNT(names); i++) if (names[i].key == key) return names[i].name;
    if (key >= KEY_F1 && key <= KEY_F12) return arena_printf(&app.ui->frame, "f%d", key - KEY_F1 + 1);
    if (key <= 32 || key >= 0x110000) return NULL;
    char s[5] = "";
    s[utf8_put(s, (u32)key)] = 0;
    return arena_strndup(&app.ui->frame, s, strlen(s));
}
// One key press as part of a combination; NULL if it is only a modifier or nothing we can name
static const char *press_name(const Event *ev, int n, int i) {
    const Event *e = &ev[i];
    int hard = e->mods & (MOD_CTRL | MOD_ALT | MOD_SUPER);
    bool letter = (e->key >= 'a' && e->key <= 'z') || (e->key >= '0' && e->key <= '9') || e->key > 127;
    if (!hard && (!letter || (e->key >= '0' && e->key <= '9' && e->mods)) && e->key > 32 && e->key < 127) // a sign: what it types, whatever key makes it
        for (int k = i + 1; k < n && ev[k].type != EV_KEY; k++)
            if (ev[k].type == EV_TEXT && ev[k].text && ev[k].text[0] > 32 && !ev[k].text[1]) return ev[k].text[0] == '+' ? "plus" : arena_strndup(&app.ui->frame, ev[k].text, 1);
    const char *name = key_name(e->key);
    if (!name) return NULL;
    return arena_printf(&app.ui->frame, "%s%s%s%s%s", e->mods & MOD_CTRL ? "ctrl+" : "", e->mods & MOD_ALT ? "alt+" : "", e->mods & MOD_SUPER ? "super+" : "",
                        e->mods & MOD_SHIFT ? "shift+" : "", name);
}
static Cmd owner(const char *combo) { // who has it now, also as the start of a longer sequence
    size_t n = strlen(combo);
    for (int c = 1; c < CMD_COUNT; c++) {
        const char *k = cmd_key((Cmd)c);
        if (!k || c == (int)ks.cmd) continue;
        size_t m = strlen(k);
        if (!strcmp(k, combo) || (m > n && !strncmp(k, combo, n) && k[n] == ' ') || (n > m && !strncmp(k, combo, m) && combo[m] == ' ')) return (Cmd)c;
    }
    return CMD_NONE;
}
static void start(Cmd c) {
    ks.cmd = c;
    ks.combo[0] = 0;
    ks.conflict = false;
    ui_focus(app.ui, 0);
}
static void finish(void) {
    ks.taken = owner(ks.combo);
    if (ks.taken) { ks.conflict = true; return; }
    cmd_set_key(ks.cmd, ks.combo);
    ks.cmd = CMD_NONE;
}
static void listen(void) {
    UI *ui = app.ui;
    if (!ks.cmd || ks.conflict) return;
    ui_capture_escape(ui);
    int n;
    Event *ev = ui_events(ui, &n);
    for (int i = 0; i < n && !ks.conflict && ks.cmd; i++) {
        if (ev[i].type != EV_KEY || !ev[i].down || !ev[i].key || ev[i].repeat) continue;
        bool plain = !(ev[i].mods & (MOD_CTRL | MOD_ALT | MOD_SUPER));
        if (ev[i].key == KEY_ESC && plain) { ev[i].key = KEY_NONE; ks.cmd = CMD_NONE; return; }
        const char *name = press_name(ev, n, i);
        ev[i].key = KEY_NONE;
        if (!name) continue;
        size_t m = strlen(ks.combo);
        if (m + strlen(name) + 2 > sizeof ks.combo) continue;
        snprintf(ks.combo + m, sizeof ks.combo - m, "%s%s", m ? " " : "", name);
        ks.last = ui->now;
        if (m || !plain) finish(); // two steps are enough; with a modifier one is
    }
    if (ks.cmd && ks.combo[0] && !ks.conflict) {
        double left = ks.last + .9 - ui->now;
        if (left <= 0) finish();
        else ui_repaint_in(ui, left + .01);
    }
}

// ── The page ────────────────────────────────────────────────────
static void command_row(Cmd c) {
    UI *ui = app.ui;
    const CmdInfo *info = cmd_info(c);
    if (!info->name || !*info->name) return;
    const char *key = cmd_key(c);
    const char *words = arena_printf(&ui->frame, "%s %s %s", info->words ? info->words : "", key ? key : "", key ? key_text(key) : "");
    Rect r;
    ui_push_id(ui, ID("cmd-%d", c));
    bool mine = ks.cmd == c;
    if (!mine) {
        const char *set = tr("Set");
        float w = key ? CLAMP(pf.w - 200, 120, 200) : ui_button_width(ui, IC_NONE, set, BTN_QUIET);
        if (pref_row_as(OURS, info->name, NULL, words, w, &r)) {
            Id id = ID("keys");
            if (key) {
                Rect hit = r;
                Hit h = ui_hit(ui, id, hit);
                float kw = ui_keycaps(ui, r.x + r.w, r.y + (r.h - 24) / 2, 24, 1, key);
                Rect around = rect(r.x + r.w - kw - 6, r.y, kw + 12, r.h);
                if (h.hover) { dl_border(ui->d, around, ui->t->text3, 6, 1); ui_cursor(ui, CUR_POINTER); }
                if (ui_focus_visible(ui, id)) ui_focus_ring(ui, around, 6);
                ui_tooltip(ui, id, hit, tr("Change these keys"));
                ui_access(ui, id, hit, "button", tr(info->name), key_text(key));
                if (h.clicked) start(c);
            } else {
                if (ui_button(ui, id, r, IC_NONE, set, BTN_QUIET)) start(c);
                ui_access(ui, id, r, "button", arena_printf(&ui->frame, "%s: %s", set, tr(info->name)), NULL);
            }
        }
        ui_pop_id(ui);
        return;
    }
    // Waiting for keys
    if (!pf.first) ui_separator(ui, rect(pf.x, pf.y, pf.w, 1));
    pf.first = false;
    float h = ks.conflict ? 124 : 96;
    Rect box = pref_block(h);
    dl_rect(ui->d, inset(box, -12, 0), ui->t->hover, 6);
    ui_frame(ui, inset(box, -12, 0), 6, 2);
    ui_text(ui, rect(box.x, box.y + 10, box.w * .6f, 28), T_BODY_MED, ui->t->text, -1, tr(info->name));
    if (ks.combo[0]) ui_keycaps(ui, box.x + box.w, box.y + 12, 24, 1, ks.combo);
    else ui_text(ui, rect(box.x + box.w * .4f, box.y + 10, box.w * .6f, 28), T_BODY, ui->t->text2, 1, tr("Press the new keys"));
    float y = box.y + h - 42, x = box.x + box.w;
    if (ks.conflict) {
        pf.y = box.y + 44;
        pref_para(box.x, box.w, T_BODY, ui->t->text, arena_printf(&ui->frame, tr("These keys already belong to “%s”."), tr(cmd_info(ks.taken)->name)));
        pf.y = box.y + h;
        const char *use = tr("Use them here");
        float w = ui_button_width(ui, IC_NONE, use, BTN_PRIMARY);
        x -= w;
        if (ui_button(ui, ID("use"), rect(x, y, w, 32), IC_NONE, use, BTN_PRIMARY)) {
            // The other one loses them, also when only the beginning is the same
            const char *k = cmd_key(ks.taken);
            if (k && strcmp(k, ks.combo)) cmd_set_key(ks.taken, "");
            cmd_set_key(ks.cmd, ks.combo);
            ks.cmd = CMD_NONE;
        }
    } else {
        char name[64];
        snprintf(name, sizeof name, "key.%s", cmd_slug(c));
        const char *none = tr("No shortcut"), *back = tr("Back to the usual keys");
        float w = ui_button_width(ui, IC_NONE, none, 0);
        x -= w;
        if (key && ui_button(ui, ID("none"), rect(x, y, w, 32), IC_NONE, none, 0)) { cmd_set_key(c, ""); ks.cmd = CMD_NONE; }
        if (!key) x += w + 8;
        if (setting_get(name)) {
            w = ui_button_width(ui, IC_NONE, back, 0);
            x -= w + 8;
            if (ui_button(ui, ID("usual"), rect(x, y, w, 32), IC_NONE, back, 0)) { cmd_set_key(c, NULL); ks.cmd = CMD_NONE; }
        }
    }
    const char *cancel = tr("Cancel");
    float w = ui_button_width(ui, IC_NONE, cancel, BTN_QUIET);
    if (ui_button(ui, ID("cancel"), rect(box.x - 12, y, w, 32), IC_NONE, cancel, BTN_QUIET)) ks.cmd = CMD_NONE;
    ui_pop_id(ui);
}
void page_keys(void) {
    UI *ui = app.ui;
    static const char *const presets[] = {"default", "gmail", "vim"};
    static const struct { const char *title; Cmd from, to; } groups[] = {
        {"Writing", CMD_COMPOSE, CMD_REDIRECT}, {"With a conversation", CMD_ARCHIVE, CMD_UNSUBSCRIBE}, {"In the list", CMD_NEXT, CMD_SELECT_ALL},
        {"Go to", CMD_GO_INBOX, CMD_GO_CONTACTS}, {"Anywhere", CMD_UNDO, CMD_REDO}, {NULL, CMD_SEARCH, CMD_REFRESH}, {NULL, CMD_THEME, CMD_QUIT}};
    static Buf find;
    listen();
    if (!pf.needle) {
        const char *const names[] = {tr("Fosta"), "Gmail", "Vim"};
        int at = 0;
        for (int i = 0; i < 3; i++) if (str_eq(cfg.keys, presets[i])) at = i;
        if (pref_choice("Start from", "Keys that you changed yourself stay as they are.", "preset gmail vim", names, 3, &at)) {
            strcpy(cfg.keys, presets[at]);
            settings_changed();
        }
        pf.y += 8;
        pref_field(ID("key-search"), pref_block(32), &find, (FieldOpt){.placeholder = tr("Search by action or keys"), .icon = IC_SEARCH, .clearable = true, .type = T_BODY});
        if (find.n) { // the same search as everywhere, limited to this page
            pf.needle = find.p;
            pf.page_shown = pf.first = true;
            int before = pf.hits;
            pf.y += 8;
            for (int c = 1; c < CMD_COUNT; c++) command_row((Cmd)c);
            pf.needle = NULL;
            if (pf.hits == before) { pf.y += 12; pref_note("No action or keys like this."); }
            return;
        }
    }
    for (int g = 0; g < COUNT(groups); g++) {
        if (groups[g].title) pref_section_as(OURS, groups[g].title, NULL);
        for (int c = groups[g].from; c <= (int)groups[g].to; c++) command_row((Cmd)c);
    }
}
