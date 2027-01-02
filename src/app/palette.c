// Ctrl+K: everything the app can do and everywhere it can go, by typing; and
// the sheet that lists the shortcuts.
#include "app/shell.h"
#include "app/tr.h"
#include "sys/a11y.h"
#include <math.h>

typedef enum { K_CMD, K_BOX, K_LABEL, K_PAGE, K_SETTING, K_LETTERS, K_WRITE, K_SEARCH, K_HEAD } Kind;
typedef struct { Kind kind; int id, score; Icon icon; Color dot; const char *label, *detail, *arg; } Entry;

static Vec(Entry) entries;
static struct { Buf text; int at; float mx, my; bool was_open; float top; } pal;
static int recent[6]; // commands and places lately chosen here
static int nrecent;

static const struct { int page; const char *name, *words; } pages[] = {
    {PAGE_GENERAL, "Language", "ქართული english start login tray"}, {PAGE_LOOK, "Look", "theme dark light density text size font columns layout"},
    {PAGE_ACCOUNTS, "Accounts", "add account server password identity storage"}, {PAGE_WRITING, "Writing", "signature spelling markdown undo send delay"},
    {PAGE_READING, "Reading", "pictures images mark read conversations"}, {PAGE_NOTIFY, "Notifications", "sound quiet hours"},
    {PAGE_RULES, "Rules", "filter sieve sort automatically"}, {PAGE_LABELS, "Labels", "tags colours"}, {PAGE_TEMPLATES, "Templates", "snippets canned"},
    {PAGE_VACATION, "Automatic reply", "vacation away holiday out of office auto"}, {PAGE_KEYS, "Shortcuts", "keyboard keys gmail vim"},
    {PAGE_PRIVACY, "Privacy", "tracking receipts lock block"}, {PAGE_ABOUT, "About Fosta", "version"},
};

// The settings themselves, by the names they have on their pages, and what else people call them
static const struct { int page; const char *name, *words; } settings[] = {
    {PAGE_GENERAL, "Clock", "24 12 hours am pm time"}, {PAGE_GENERAL, "Weeks start on", "calendar monday sunday"}, {PAGE_GENERAL, "Start when you log in", "autostart boot"},
    {PAGE_GENERAL, "Keep running when the window is closed", "tray background quit"}, {PAGE_GENERAL, "After archiving or deleting", "advance next previous"},
    {PAGE_GENERAL, "Swipe to the left", "touchpad gesture"}, {PAGE_GENERAL, "Swipe to the right", "touchpad gesture"},
    {PAGE_GENERAL, "Buttons on a letter in the list", "hover actions quick mouse"},
    {PAGE_LOOK, "Accent colour", "accent color yellow blue green purple grey highlight"}, {PAGE_LOOK, "Spacing", "density compact roomy"}, {PAGE_LOOK, "Text size", "font zoom bigger smaller scale"}, {PAGE_LOOK, "Reading font", "typeface serif monospace"},
    {PAGE_LOOK, "Preview lines in the list", "preview snippet"}, {PAGE_LOOK, "Stamps", "avatar picture"}, {PAGE_LOOK, "Layout", "columns panes split"},
    {PAGE_LOOK, "Group the list by date", "today yesterday headings"}, {PAGE_LOOK, "Split the inbox", "categories focused tabs"}, {PAGE_LOOK, "Reduce motion", "animation accessibility"},
    {PAGE_WRITING, "Time to take back a letter", "undo send delay"}, {PAGE_WRITING, "Format as you type", "markdown"}, {PAGE_WRITING, "Check spelling", "dictionary"},
    {PAGE_WRITING, "Signatures", "identity footer"}, {PAGE_READING, "Group letters into conversations", "threads"}, {PAGE_READING, "Newest letter on top", "order conversation"},
    {PAGE_READING, "Mark a letter as read", "seen unread"}, {PAGE_READING, "Darken letters in dark mode", "night original colours"},
    {PAGE_READING, "Translate with", "translation command"}, {PAGE_READING, "Summarise with", "summary command ai"},
    {PAGE_NOTIFY, "Notify about new mail", "alerts popup"}, {PAGE_NOTIFY, "What a notification shows", "preview content private sender subject text"}, {PAGE_NOTIFY, "Play a sound", "ring audio"},
    {PAGE_NOTIFY, "Be quiet at night", "do not disturb quiet hours"}, {PAGE_VACATION, "Reply while I am away", "vacation holiday out of office"},
    {PAGE_PRIVACY, "Load pictures from the internet", "remote images tracking pixels"}, {PAGE_PRIVACY, "Clean links", "tracking parameters utm"},
    {PAGE_PRIVACY, "Check for withdrawn certificates", "smime signature revoked revocation crl issuer authority"},
    {PAGE_PRIVACY, "Confirm that a letter was read", "read receipts mdn"}, {PAGE_PRIVACY, "Lock with a passphrase", "password pin security"},
    {PAGE_ABOUT, "Space for letters and attachments", "cache size limit disk storage"}, {PAGE_ACCOUNTS, "Import from another program", "thunderbird outlook apple mail mbox eml vcard ics bring over move migrate"},
    {PAGE_ABOUT, "Export everything", "backup mbox takeout"}, {PAGE_ABOUT, "Delete everything", "reset wipe erase"},
};

// ── What matches ────────────────────────────────────────────────
static void add(Entry e) { vec_push(&entries, e); }
static void add_head(const char *label) { add((Entry){.kind = K_HEAD, .label = label}); }
static void add_cmd(Cmd c, int score) {
    const CmdInfo *i = cmd_info(c);
    add((Entry){.kind = K_CMD, .id = c, .score = score, .icon = i->icon, .label = cmd_label(c)});
}
static int score_of(const char *q, const char *name, const char *words) {
    int a = fuzzy(q, name), b = words ? fuzzy(q, words) / 2 : 0;
    if (!a && !b && words) { // "mark mail": one word from the name, one from the words
        a = fuzzy(q, arena_printf(&app.ui->frame, "%s %s", name, words)) / 3;
    }
    return MAX(a, b);
}
static int by_score(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    return x->score != y->score ? y->score - x->score : (int)strlen(x->label) - (int)strlen(y->label);
}
static void collect_all(void) { // nothing typed yet: what is likely now
    int *v;
    if (nrecent) {
        add_head(tr("Recent"));
        for (int i = 0; i < nrecent; i++) if (cmd_enabled((Cmd)recent[i])) add_cmd((Cmd)recent[i], 0);
        if (entries.v[entries.n - 1].kind == K_HEAD) entries.n--;
    }
    if (app.view == VIEW_MAIL && targets(&v)) {
        add_head(app.selected.n > 1 ? arena_printf(&app.ui->frame, tr("With the %d selected"), app.selected.n) : tr("With this conversation"));
        static const Cmd cmds[] = {CMD_REPLY, CMD_ARCHIVE, CMD_SNOOZE, CMD_MOVE, CMD_LABEL};
        for (int i = 0; i < COUNT(cmds); i++) if (cmd_enabled(cmds[i])) add_cmd(cmds[i], 0);
    }
    add_head(tr("Anywhere"));
    static const Cmd cmds[] = {CMD_COMPOSE, CMD_SEARCH, CMD_GO_INBOX, CMD_GO_CALENDAR, CMD_GO_CONTACTS, CMD_NEW_EVENT, CMD_SETTINGS, CMD_SHORTCUTS};
    for (int i = 0; i < COUNT(cmds); i++) add_cmd(cmds[i], 0);
}
static bool has(const int *v, int n, int x) {
    for (int i = 0; i < n; i++) if (v[i] == x) return true;
    return false;
}
static const char *open_box(int box) { return arena_printf(&app.ui->frame, tr("Open %s"), box_title(box)); } // "Archive" alone would be the command
static void collect(const char *q) {
    UI *ui = app.ui;
    entries.n = 0;
    int *v;
    bool on_mail = app.view == VIEW_MAIL && targets(&v) > 0;
    while (*q == ' ') q++;
    if (!*q) { collect_all(); return; }
    Vec(int) reached = {0}; // mailboxes that a command leads to: once is enough, and the command shows its key
    for (int c = 1; c < CMD_COUNT; c++) {
        if (c == CMD_PALETTE || c == CMD_OPEN || c == CMD_NEXT || c == CMD_PREV || c == CMD_BACK || !cmd_enabled((Cmd)c)) continue;
        const CmdInfo *i = cmd_info((Cmd)c);
        int s = score_of(q, cmd_label((Cmd)c), i->words);
        if (!s && lang_is_ka()) s = score_of(q, i->name, NULL);
        for (int k = 0; s && k < nrecent; k++) if (recent[k] == c) s += 40 - 6 * k;
        // With a letter at hand, what can be done with it comes before places of the same name
        if (s) add_cmd((Cmd)c, s + (on_mail && cmd_needs_mail((Cmd)c) ? 60 : 10));
        if (s && cmd_box((Cmd)c)) vec_push(&reached, cmd_box((Cmd)c));
    }
    static const int smart[] = {SMART_ALL_INBOXES, SMART_UNREAD, SMART_STARRED, SMART_TODAY, SMART_ATTACHMENTS, SMART_ALL_MAIL};
    for (int i = 0; i < COUNT(smart); i++) {
        int s = fuzzy(q, box_title(smart[i]));
        if (s && !has(reached.v, reached.n, smart[i])) add((Entry){.kind = K_BOX, .id = smart[i], .score = s + 20, .icon = box_icon(smart[i]), .label = open_box(smart[i]), .detail = tr("Mailbox")});
    }
    for (int i = 0; i < box_count(); i++) {
        Mailbox *b = box_at(i), *up = box_get(b->parent);
        int s = fuzzy(q, box_title(b->id));
        Account *a = account_count() > 1 ? account_get(b->account) : NULL;
        if (s && !has(reached.v, reached.n, b->id)) add((Entry){.kind = K_BOX, .id = b->id, .score = s + 30, .icon = box_icon(b->id), .label = open_box(b->id), .detail = a ? a->name : up ? up->name : tr("Mailbox")});
    }
    vec_free(&reached);
    for (int i = 0; i < label_count(); i++) {
        Label *l = label_at(i);
        int s = fuzzy(q, l->name);
        if (s) add((Entry){.kind = K_LABEL, .id = l->id, .score = s + 15, .dot = l->color | 0xFF000000, .label = l->name, .detail = tr("Label")});
    }
    for (int i = 0; i < COUNT(pages); i++) {
        int s = score_of(q, tr(pages[i].name), pages[i].words);
        if (s) add((Entry){.kind = K_PAGE, .id = pages[i].page, .score = s, .icon = IC_SETTINGS, .label = tr(pages[i].name), .detail = tr("Settings")});
    }
    for (int i = 0; i < COUNT(settings); i++) {
        int s = score_of(q, tr(settings[i].name), settings[i].words);
        if (!s && lang_is_ka()) s = score_of(q, settings[i].name, NULL);
        if (s) add((Entry){.kind = K_SETTING, .id = i, .score = s, .icon = IC_SETTINGS, .label = tr(settings[i].name), .detail = tr("Settings")});
    }
    Addr people[4];
    int n = contact_complete(q, people, COUNT(people));
    for (int i = 0; i < n; i++) {
        const char *name = person_name(people[i].email, people[i].name);
        char *email = arena_printf(&ui->frame, "%s", people[i].email);
        add((Entry){.kind = K_LETTERS, .score = 210 - i * 30, .icon = IC_PERSON, .label = arena_printf(&ui->frame, tr("Letters from %s"), name), .detail = email, .arg = email});
        add((Entry){.kind = K_WRITE, .score = 205 - i * 30, .icon = IC_COMPOSE, .label = arena_printf(&ui->frame, tr("Write to %s"), name), .detail = email, .arg = email});
    }
    Suggestion past[12];
    n = mail_suggest(q, (int)strlen(q), past, COUNT(past));
    for (int i = 0, k = 0; i < n && k < 3; i++) {
        if (past[i].kind != 4 && past[i].kind != 5) continue;
        k++;
        char *text = arena_printf(&ui->frame, "%s", past[i].text);
        add((Entry){.kind = K_SEARCH, .score = 100, .icon = IC_CLOCK, .label = text, .detail = tr("Search"), .arg = text});
    }
    qsort(entries.v, (size_t)entries.n, sizeof *entries.v, by_score);
    entries.n = MIN(entries.n, 40);
    while (entries.n && entries.v[entries.n - 1].score < entries.v[0].score * .4f) entries.n--; // noise beside a good match
    char *text = arena_printf(&ui->frame, "%s", q);
    Entry all = {.kind = K_SEARCH, .icon = IC_SEARCH, .label = arena_printf(&ui->frame, tr("Search mail for “%s”"), text), .arg = text};
    if (entries.n && entries.v[0].score >= 100) add(all); // searching comes first when nothing fits well
    else {
        vec_push(&entries, all);
        memmove(entries.v + 1, entries.v, (size_t)(entries.n - 1) * sizeof *entries.v);
        entries.v[0] = all;
    }
}

static void run(Entry e) {
    char arg[300];
    snprintf(arg, sizeof arg, "%s", e.arg ? e.arg : "");
    app.palette_open = false;
    ui_focus(app.ui, 0);
    switch (e.kind) {
    case K_CMD:
        for (int i = 0; i < nrecent; i++) if (recent[i] == e.id) { memmove(recent + i, recent + i + 1, (size_t)(nrecent - i - 1) * sizeof *recent); nrecent--; }
        nrecent = MIN(nrecent, 3);
        memmove(recent + 1, recent, (size_t)nrecent * sizeof *recent);
        recent[0] = e.id;
        nrecent++;
        cmd_run((Cmd)e.id);
        break;
    case K_BOX: go_box(e.id); break;
    case K_LABEL: go_label(e.id); break;
    case K_PAGE: settings_open(e.id); break;
    case K_SETTING: settings_open_at(settings[e.id].page, settings[e.id].name); break;
    case K_LETTERS: {
        char q[320];
        snprintf(q, sizeof q, "from:%s", arg);
        do_search(q);
        break;
    }
    case K_WRITE: {
        Draft d = {.account = account_first() ? account_first()->id : 0};
        addrs_parse(arg, &d.to);
        compose_open(&d);
        break;
    }
    case K_SEARCH: search_remember(arg); do_search(arg); break;
    case K_HEAD: break;
    }
}

// ── The palette ─────────────────────────────────────────────────
#define LINE_H 36.0f
#define HEAD_H 28.0f
static int next_choice(int i, int dir) {
    for (int k = 0; k < entries.n; k++) {
        i = (i + dir + entries.n) % entries.n;
        if (entries.v[i].kind != K_HEAD) return i;
    }
    return 0;
}
void view_palette(void) {
    UI *ui = app.ui;
    Id field = ID("palette field"), list = ID("palette list");
    float dim = ui_anim(ui, ID("palette dim"), app.palette_open ? 1 : 0, app.palette_open ? .18f : .09f); // comes and goes with the panel
    if (dim > 0) dl_rect(ui->d, rect(0, 0, ui->w, ui->h), with_alpha(ui->t->dark ? 0x8C0A0F16 : 0x5217202C, dim), 0); // the ground that dialogs have
    if (!app.palette_open) { pal.was_open = false; return; }
    if (!pal.was_open) {
        pal.text.n = 0;
        if (pal.text.p) pal.text.p[0] = 0;
        pal.at = 0;
    }
    const char *q = pal.text.p ? pal.text.p : "";
    collect(q);
    float h = 0;
    for (int i = 0; i < entries.n; i++) h += entries.v[i].kind == K_HEAD ? HEAD_H + (i ? 8 : 0) : LINE_H;
    // Hangs from a fixed top edge, as high as what was found
    Rect body;
    Id sheet = ID("palette");
    float most = 56 + 1 + 16 + HEAD_H * 2 + 8 + 9 * LINE_H, w = MIN(600, ui->w - 32);
    if (!pal.was_open) {
        pal.top = MAX(24, floorf((ui->h - most) * .4f));
        ui_popup_open(ui, sheet, rect(floorf((ui->w - w) / 2), pal.top - 6, w, 0));
    }
    float tall = ui_anim(ui, ID("palette tall"), MIN(MIN(56 + 1 + h + 16, most), ui->h - pal.top - 24), .14f);
    if (!ui_popup_begin(ui, sheet, w, tall, &body)) { app.palette_open = false; ui_repaint(ui); return; }
    const Theme *t = ui->t;
    if (!pal.was_open) a11y_say(tr(cmd_info(CMD_PALETTE)->name), false), ui_focus(ui, field), pal.mx = ui->mx, pal.my = ui->my;
    pal.was_open = true;
    if (pal.at >= entries.n) pal.at = 0;
    if (entries.n && entries.v[pal.at].kind == K_HEAD) pal.at = next_choice(pal.at, 1);
    int go = -1, before = pal.at;
    if (ui_key(ui, KEY_DOWN, 0)) pal.at = next_choice(pal.at, 1);
    if (ui_key(ui, KEY_UP, 0)) pal.at = next_choice(pal.at, -1);
    if (ui_key(ui, KEY_ENTER, 0) && entries.n) go = pal.at;
    if (ui_shortcut(ui, cmd_key(CMD_PALETTE) ? cmd_key(CMD_PALETTE) : "ctrl+k")) app.palette_open = false;
    Rect head = cut_top(&body, 56);
    dl_icon(ui->d, IC_SEARCH, head.x + 20, head.y + 19, 18, t->text2);
    int f = ui_field(ui, field, rect(head.x + 46, head.y + 8, head.w - 66, 40), &pal.text, (FieldOpt){.placeholder = tr("Do something, go somewhere, find someone"), .borderless = true, .type = T_READ});
    if (f & FIELD_CHANGED) pal.at = 0, before = 0, *ui_scroll_offset(ui, list) = 0, ui_repaint(ui);
    if (f & FIELD_ESC) app.palette_open = false;
    ui_separator(ui, rect(body.x, body.y, body.w, 1));
    cut_top(&body, 1);
    bool moved = ui->mx != pal.mx || ui->my != pal.my;
    pal.mx = ui->mx, pal.my = ui->my;
    if (pal.at != before) {
        float y = 8;
        for (int i = 0; i < pal.at; i++) y += entries.v[i].kind == K_HEAD ? HEAD_H + (i ? 8 : 0) : LINE_H;
        ui_scroll_to(ui, list, y - 8, LINE_H + 16);
    }
    Scroll s = ui_scroll_begin(ui, list, body, h + 16);
    float y = body.y + 8 - *s.offset;
    for (int i = 0; i < entries.n; i++) {
        Entry *e = &entries.v[i];
        if (e->kind == K_HEAD) {
            if (i) y += 8;
            ui_text(ui, rect(body.x + 20, y, body.w - 40, HEAD_H), T_SMALL, t->text2, -1, e->label);
            y += HEAD_H;
            continue;
        }
        Rect line = rect(body.x + 8, y, body.w - 16, LINE_H);
        y += LINE_H;
        if (line.y > body.y + body.h || line.y + LINE_H < body.y) continue;
        Id id = ID("palette %d", i);
        Hit hit = ui_hit(ui, id, line);
        ui_access(ui, id, line, "menuitem", e->label, e->detail);
        if (hit.hover && moved) pal.at = i;
        if (pal.at == i) ui_access_active(ui, field, id);
        if (hit.clicked) go = i;
        if (pal.at == i) dl_rect(ui->d, line, t->hover, 6);
        if (e->dot) dl_circle(ui->d, line.x + 21, line.y + LINE_H / 2, 4.5f, e->dot);
        else dl_icon(ui->d, e->icon, line.x + 12, line.y + 9, 18, pal.at == i ? t->text : t->text2);
        float right = line.x + line.w - 12;
        const char *key = e->kind == K_CMD ? cmd_key((Cmd)e->id) : NULL;
        if (key) right -= ui_keycaps(ui, right, line.y + 8, 20, 1, key) + 12;
        else if (e->detail) {
            float dw = MIN(text_width_l(ui->d, ui_type(ui, T_SMALL), e->detail, -1), line.w * .4f);
            ui_text(ui, rect(right - dw - 1, line.y, dw + 1, LINE_H), T_SMALL, t->text2, 1, e->detail);
            right -= dw + 12;
        }
        ui_text(ui, rect(line.x + 42, line.y, right - line.x - 42, LINE_H), T_BODY, t->text, -1, e->label);
    }
    ui_scroll_end(ui, &s);
    ui_popup_end(ui);
    if (!app.palette_open) ui_popup_close(ui, sheet);
    if (go >= 0) ui_popup_close(ui, sheet), run(entries.v[go]);
}

// ── The sheet of shortcuts ──────────────────────────────────────
typedef struct { const char *title; Cmd cmds[14]; } Group;
static const Group groups[] = {
    {"In the list", {CMD_NEXT, CMD_PREV, CMD_OPEN, CMD_BACK, CMD_SELECT, CMD_SELECT_ALL, CMD_SEARCH, CMD_MARK_ALL_READ, CMD_REFRESH}},
    {"In a letter", {CMD_FIND, CMD_ZOOM_IN, CMD_ZOOM_OUT, CMD_ZOOM_RESET, CMD_PRINT, CMD_SAVE_EML, CMD_SOURCE}},
    {"With a conversation", {CMD_ARCHIVE, CMD_TRASH, CMD_TOGGLE_READ, CMD_STAR, CMD_PIN, CMD_SNOOZE, CMD_MOVE, CMD_COPY, CMD_LABEL, CMD_MUTE, CMD_SPAM, CMD_NEW_WINDOW}},
    {"Writing", {CMD_COMPOSE, CMD_REPLY, CMD_REPLY_ALL, CMD_FORWARD}},
    {"Go to", {CMD_GO_INBOX, CMD_GO_STARRED, CMD_GO_SNOOZED, CMD_GO_SENT, CMD_GO_DRAFTS, CMD_GO_ARCHIVE, CMD_GO_ALL, CMD_GO_MAIL, CMD_GO_CALENDAR, CMD_GO_CONTACTS}},
    {"Anywhere", {CMD_PALETTE, CMD_UNDO, CMD_REDO, CMD_NEW_EVENT, CMD_NEW_CONTACT, CMD_SIDEBAR, CMD_BESIDE, CMD_THEME, CMD_SETTINGS, CMD_SHORTCUTS, CMD_QUIT}},
};
#define KEY_LINE 28.0f
static float group_height(const Group *g) {
    int n = 0;
    for (int i = 0; i < COUNT(g->cmds) && g->cmds[i]; i++) n += cmd_key(g->cmds[i]) != NULL;
    return 32 + (float)n * KEY_LINE + 20;
}
void view_shortcuts(void) {
    UI *ui = app.ui;
    if (!app.shortcuts_open) return;
    float w = MIN(920, ui->w - 32);
    int cols = w >= 860 ? 3 : w >= 560 ? 2 : 1;
    float total = 0, tallest = 0;
    for (int i = 0; i < COUNT(groups); i++) total += group_height(&groups[i]);
    // Groups in reading order, a new column where the share of one is reached
    float col_h[3] = {0};
    int col_of[COUNT(groups)];
    for (int i = 0, c = 0; i < COUNT(groups); i++) {
        float h = group_height(&groups[i]);
        if (c + 1 < cols && col_h[c] > 0 && col_h[c] + h * .5f > total / (float)cols) c++;
        col_of[i] = c;
        col_h[c] += h;
        tallest = MAX(tallest, col_h[c]);
    }
    // Where the heading and the button have no room side by side, the button stands in a line of its own
    const char *change = tr("Change shortcuts"), *name_of = tr("Keyboard shortcuts");
    const float bw = ui_button_width(ui, IC_NONE, change, BTN_SMALL);
    const bool low = 24 + text_width_l(ui->d, ui_type(ui, T_TITLE), name_of, -1) + 16 + bw + 60 > w;
    const float under = low ? 40 : 0;
    Rect body;
    if (!ui_modal_begin(ui, ID("shortcuts"), &app.shortcuts_open, w, MIN(72 + under + tallest + 12, ui->h - 48), &body)) return;
    const Theme *t = ui->t;
    Rect head = cut_top(&body, 64 + under);
    const Rect title = rect(head.x + 24, head.y, head.w - 24 - (low ? 56 : bw + 76), 64);
    ui_text(ui, title, T_TITLE, t->text, -1, name_of);
    ui_access(ui, ID("shortcuts title"), title, "heading", name_of, NULL);
    if (ui_icon_button(ui, ID("shortcuts close"), rect(head.x + head.w - 48, head.y + 16, 32, 32), IC_CLOSE, arena_printf(&ui->frame, "%s|Esc", tr("Close")), 0)) app.shortcuts_open = false;
    if (ui_button(ui, ID("shortcuts change"), low ? rect(head.x + 24, head.y + 62, MIN(bw, head.w - 48), 28) : rect(head.x + head.w - 60 - bw, head.y + 18, bw, 28), IC_NONE, change, BTN_SMALL)) app.shortcuts_open = false, settings_open_at(PAGE_KEYS, "Start from"); // the keys of Gmail and Vim are the first thing to see there
    Scroll s = ui_scroll_begin(ui, ID("shortcuts list"), body, tallest + 12);
    float gap = 40, cw = (body.w - 48 - gap * (float)(cols - 1)) / (float)cols, y[3] = {0};
    for (int i = 0; i < COUNT(groups); i++) {
        int c = col_of[i];
        float x = body.x + 24 + (cw + gap) * (float)c, at = body.y - *s.offset + y[c];
        ui_text(ui, rect(x, at, cw, 28), T_BODY_BOLD, t->text, -1, tr(groups[i].title));
        ui_access(ui, ID("shortcuts group %d", i), rect(x, at, cw, 28), "heading", tr(groups[i].title), NULL);
        at += 32;
        for (int k = 0; k < COUNT(groups[i].cmds) && groups[i].cmds[k]; k++) {
            const char *key = cmd_key(groups[i].cmds[k]);
            if (!key) continue;
            float kw = ui_keycaps(ui, x + cw, at + 4, 20, 1, key);
            const char *name = tr(cmd_info(groups[i].cmds[k])->name);
            ui_text(ui, rect(x, at, cw - kw - 12, KEY_LINE), T_BODY, t->text2, -1, name);
            ui_access(ui, ID("shortcuts line %d", groups[i].cmds[k]), rect(x, at, cw, KEY_LINE), "text", name, key_text(key));
            at += KEY_LINE;
        }
        y[c] += group_height(&groups[i]);
    }
    ui_scroll_end(ui, &s);
    ui_modal_end(ui);
}
