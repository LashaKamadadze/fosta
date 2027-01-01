// Everything the app can do, in one table: behind the menus, the shortcuts, the
// palette, swipes and hover actions.
#include "app/calendar.h"
#include "app/compose.h"
#include "app/prefs.h"
#include "app/shell.h"
#include "base/loop.h"
#include <time.h>

#define NEEDS_MAIL 1  // enabled only with something to act on
#define LEAVES 2      // takes the mail out of the list
#define ONE 4         // for one conversation, not for several at once

typedef struct { CmdInfo info; const char *slug; int flags; const char *gmail, *vim; } Entry; // gmail, vim: NULL as in the default
static const Entry table[CMD_COUNT] = {
#define C(id, slug, name, icon, key, gmail, vim, flags, words) [id] = {{id, name, icon, key, words}, slug, flags, gmail, vim}
    C(CMD_COMPOSE, "compose", "New letter", IC_COMPOSE, "c", NULL, NULL, 0, "write compose mail letter"),
    C(CMD_REPLY, "reply", "Reply", IC_REPLY, "r", NULL, NULL, NEEDS_MAIL | ONE, "answer"),
    C(CMD_REPLY_ALL, "reply-all", "Reply to all", IC_REPLY_ALL, "a", NULL, "shift+r", NEEDS_MAIL | ONE, "answer everybody"),
    C(CMD_FORWARD, "forward", "Forward", IC_FORWARD, "f", NULL, NULL, NEEDS_MAIL | ONE, "send on"),
    C(CMD_FORWARD_FILE, "forward-file", "Forward as attachment", IC_ATTACH, "", NULL, NULL, NEEDS_MAIL | ONE, "eml file"),
    C(CMD_REDIRECT, "redirect", "Redirect", IC_ARROW_RIGHT, "", NULL, NULL, NEEDS_MAIL | ONE, "resend bounce"),
    C(CMD_ARCHIVE, "archive", "Archive|verb", IC_ARCHIVE, "e", NULL, NULL, NEEDS_MAIL | LEAVES, "done file away"),
    C(CMD_TRASH, "delete", "Delete", IC_TRASH, "delete", "#", "d d", NEEDS_MAIL | LEAVES, "trash remove bin"),
    C(CMD_DELETE_FOREVER, "delete-forever", "Delete for good", IC_TRASH, "shift+delete", NULL, NULL, NEEDS_MAIL | LEAVES, "erase destroy permanently"),
    C(CMD_SPAM, "spam", "Report spam", IC_SPAM, "!", NULL, NULL, NEEDS_MAIL | LEAVES, "junk"),
    C(CMD_READ, "read", "Mark as read", IC_READ, "shift+i", NULL, NULL, NEEDS_MAIL, "seen"),
    C(CMD_UNREAD, "unread", "Mark as unread", IC_UNREAD, "shift+u", NULL, NULL, NEEDS_MAIL, "unseen new"),
    C(CMD_TOGGLE_READ, "toggle-read", "Mark as read or unread", IC_UNREAD, "u", "", "t", NEEDS_MAIL, "seen"),
    C(CMD_STAR, "star", "Star", IC_STAR, "s", NULL, "*", NEEDS_MAIL, "flag favourite important unstar"),
    C(CMD_PIN, "pin", "Pin to the top", IC_PIN, "p", NULL, NULL, NEEDS_MAIL, "stick unpin"),
    C(CMD_SNOOZE, "snooze", "Snooze", IC_SNOOZE, "b", NULL, "z", NEEDS_MAIL | LEAVES, "later postpone hide"),
    C(CMD_MOVE, "move", "Move to a mailbox", IC_FOLDER, "v", NULL, "m", NEEDS_MAIL | LEAVES, "folder file"),
    C(CMD_LABEL, "label", "Label", IC_LABEL, "l", NULL, NULL, NEEDS_MAIL, "tag keyword"),
    C(CMD_MUTE, "mute", "Mute conversation", IC_MUTE, "m", NULL, "shift+m", NEEDS_MAIL, "ignore silence unmute"),
    C(CMD_BLOCK, "block", "Block sender", IC_BLOCK, "", NULL, NULL, NEEDS_MAIL | ONE, "ban unblock"),
    C(CMD_UNSUBSCRIBE, "unsubscribe", "Unsubscribe", IC_UNSUBSCRIBE, "", NULL, NULL, NEEDS_MAIL | ONE, "newsletter list stop"),
    C(CMD_UNDO, "undo", "Undo", IC_UNDO, "ctrl+z", NULL, "u", 0, "take back"),
    C(CMD_REDO, "redo", "Redo", IC_REDO, "ctrl+shift+z", NULL, "ctrl+r", 0, "again"),
    C(CMD_NEXT, "next", "Next conversation", IC_ARROW_DOWN, "j", NULL, NULL, 0, "down older"),
    C(CMD_PREV, "previous", "Previous conversation", IC_ARROW_UP, "k", NULL, NULL, 0, "up newer"),
    C(CMD_OPEN, "open", "Open conversation", IC_EXPAND, "o", NULL, NULL, 0, "read enter"),
    C(CMD_BACK, "back", "Back", IC_ARROW_LEFT, "esc", NULL, NULL, 0, "close leave"),
    C(CMD_SELECT, "select", "Select conversation", IC_CHECK, "x", NULL, "space", 0, "mark tick"),
    C(CMD_SELECT_ALL, "select-all", "Select all", IC_CHECK, "ctrl+a", "* a", NULL, 0, "everything"),
    C(CMD_SEARCH, "search", "Search mail", IC_SEARCH, "/", NULL, NULL, 0, "find look"),
    C(CMD_PALETTE, "palette", "All commands", IC_COMMAND, "ctrl+k", NULL, ":", 0, "palette actions"),
    C(CMD_SETTINGS, "settings", "Settings", IC_SETTINGS, "ctrl+,", NULL, NULL, 0, "preferences options accounts"),
    C(CMD_SHORTCUTS, "shortcuts", "Keyboard shortcuts", IC_KEYBOARD, "?", NULL, NULL, 0, "keys help"),
    C(CMD_REFRESH, "refresh", "Check for mail", IC_REFRESH, "ctrl+r", NULL, "ctrl+l", 0, "sync fetch reload update"),
    C(CMD_GO_INBOX, "go-inbox", "Go to the inbox", IC_INBOX, "g i", NULL, NULL, 0, "open"),
    C(CMD_GO_STARRED, "go-starred", "Go to starred", IC_STAR, "g s", NULL, NULL, 0, "open"),
    C(CMD_GO_SENT, "go-sent", "Go to sent mail", IC_SEND, "g t", NULL, NULL, 0, "open"),
    C(CMD_GO_DRAFTS, "go-drafts", "Go to drafts", IC_DRAFT, "g d", NULL, NULL, 0, "open"),
    C(CMD_GO_ARCHIVE, "go-archive", "Go to the archive", IC_ARCHIVE, "g e", NULL, NULL, 0, "open"),
    C(CMD_GO_SNOOZED, "go-snoozed", "Go to snoozed", IC_SNOOZE, "g b", NULL, NULL, 0, "open later"),
    C(CMD_GO_ALL, "go-all", "Go to all mail", IC_INBOX, "g a", NULL, NULL, 0, "open everything"),
    C(CMD_GO_MAIL, "go-mail", "Show mail", IC_INBOX, "ctrl+1", NULL, NULL, 0, "letters"),
    C(CMD_GO_CALENDAR, "go-calendar", "Show the calendar", IC_CALENDAR, "ctrl+2", NULL, NULL, 0, "events agenda"),
    C(CMD_GO_CONTACTS, "go-contacts", "Show contacts", IC_CONTACTS, "ctrl+3", NULL, NULL, 0, "people address book"),
    C(CMD_THEME, "theme", "Light or dark", IC_MOON, "ctrl+shift+l", NULL, NULL, 0, "theme night day colours"),
    C(CMD_SIDEBAR, "sidebar", "Show or hide the sidebar", IC_SPLIT, "ctrl+\\", NULL, NULL, 0, "mailboxes column"),
    C(CMD_PRINT, "print", "Print", IC_PRINT, "ctrl+p", NULL, NULL, NEEDS_MAIL | ONE, "pdf paper"),
    C(CMD_SAVE_EML, "save", "Save as a file", IC_DOWNLOAD, "ctrl+s", NULL, NULL, NEEDS_MAIL, "eml export download"),
    C(CMD_SOURCE, "source", "Show the source", IC_CODE, "ctrl+u", NULL, NULL, NEEDS_MAIL | ONE, "raw headers original"),
    C(CMD_FIND, "find", "Find in this conversation", IC_SEARCH, "ctrl+f", NULL, NULL, 0, "search text"),
    C(CMD_ZOOM_IN, "zoom-in", "Larger text", IC_TEXT_SIZE, "ctrl+=", NULL, NULL, 0, "zoom bigger"),
    C(CMD_ZOOM_OUT, "zoom-out", "Smaller text", IC_TEXT_SIZE, "ctrl+-", NULL, NULL, 0, "zoom"),
    C(CMD_ZOOM_RESET, "zoom-reset", "Normal text size", IC_TEXT_SIZE, "ctrl+0", NULL, NULL, 0, "zoom reset"),
    C(CMD_NEW_WINDOW, "new-window", "Open in a new window", IC_WINDOW, "shift+o", NULL, NULL, NEEDS_MAIL | ONE, "separate"),
    C(CMD_MARK_ALL_READ, "mark-all-read", "Mark all as read", IC_READ, "ctrl+shift+r", NULL, NULL, 0, "seen everything mailbox"),
    C(CMD_NEW_EVENT, "new-event", "New event", IC_CALENDAR, "ctrl+shift+e", NULL, NULL, 0, "calendar appointment meeting"),
    C(CMD_NEW_CONTACT, "new-contact", "New contact", IC_PERSON, "ctrl+shift+c", NULL, NULL, 0, "person add"),
    C(CMD_RULE_FROM, "rule", "Make a rule for this sender", IC_RULES, "", NULL, NULL, NEEDS_MAIL | ONE, "filter sieve"),
    C(CMD_TO_INBOX, "to-inbox", "Move to the inbox", IC_INBOX, "shift+e", NULL, NULL, NEEDS_MAIL | LEAVES, "put back restore unarchive undelete"),
    C(CMD_COPY, "copy", "Copy to a mailbox", IC_COPY, "shift+v", NULL, NULL, NEEDS_MAIL, "duplicate folder both"),
    C(CMD_SHARE, "share", "Share with others", IC_PEOPLE, "", NULL, NULL, 0, "give access rights permission mailbox calendar address book people"),
    C(CMD_BESIDE, "calendar-beside", "Day beside the mail", IC_CALENDAR, "ctrl+shift+\\", NULL, NULL, 0, "calendar show hide column agenda today"),
    C(CMD_LETTER_EVENT, "letter-event", "Make an event from this letter", IC_CALENDAR, "", NULL, NULL, NEEDS_MAIL | ONE, "appointment meeting plan"),
    C(CMD_QUIT, "quit", "Quit", IC_LOGOUT, "ctrl+q", NULL, NULL, 0, "exit close leave"),
#undef C
};
static const struct { Cmd cmd; const char *key; } also[] = { // always there, beside the one that can be changed
    {CMD_COMPOSE, "ctrl+n"}, {CMD_REFRESH, "f5"}, {CMD_SEARCH, "ctrl+shift+f"}, {CMD_ZOOM_IN, "ctrl+shift+="}, {CMD_TRASH, "ctrl+delete"}, {CMD_UNDO, "z"}, {CMD_TRASH, "#"},
};

static const Cmd walks[] = {CMD_NEXT, CMD_PREV, CMD_ZOOM_IN, CMD_ZOOM_OUT}; // what a held key may go on doing

const CmdInfo *cmd_info(Cmd c) {
    static const CmdInfo none = {CMD_NONE, "", IC_NONE, "", ""};
    return c > CMD_NONE && c < CMD_COUNT ? &table[c].info : &none;
}
const char *cmd_slug(Cmd c) { return c > CMD_NONE && c < CMD_COUNT ? table[c].slug : ""; }
Cmd cmd_by_slug(const char *slug) {
    for (int c = 1; c < CMD_COUNT; c++) if (str_eq(table[c].slug, slug)) return (Cmd)c;
    return CMD_NONE;
}
bool cmd_needs_mail(Cmd c) { return c > CMD_NONE && c < CMD_COUNT && table[c].flags & NEEDS_MAIL; }
bool cmd_leaves(Cmd c) { return c > CMD_NONE && c < CMD_COUNT && table[c].flags & LEAVES; }

// ── A key that is held ──────────────────────────────────────────
// Its repeats may walk, scroll, write and zoom; a command it stands for runs once. Asked for every event before the
// widgets get it; `app` belongs to the main window then, so everything is judged by the window's own `ui`
static bool is_key(const char *combo, const Event *e) { // the last step of combo is this key
    if (!combo) return false;
    const char *last = strrchr(combo, ' ');
    last = last ? last + 1 : combo;
    int mods = 0;
    for (;;) {
        if (str_starts(last, "ctrl+")) mods |= MOD_CTRL, last += 5;
        else if (str_starts(last, "shift+")) mods |= MOD_SHIFT, last += 6;
        else if (str_starts(last, "alt+")) mods |= MOD_ALT, last += 4;
        else break;
    }
    return last[0] && !last[1] && e->key == last[0] && e->mods == mods;
}
bool key_held(const UI *ui, const Event *e) {
    static bool dropped; // and with it goes the text the same key makes
    if (e->type == EV_TEXT) return dropped;
    if (e->type != EV_KEY) return false;
    dropped = false;
    if (!e->repeat) return false;
    if (ui_typing((UI *)ui) || (e->key >= KEY_LEFT && e->key <= KEY_PGDN) || e->key == KEY_TAB || e->key == KEY_SPACE) return false;
    for (int i = 0; i < COUNT(walks); i++) if (is_key(cmd_key(walks[i]), e)) return false;
    return dropped = true;
}

// ── Shortcuts ───────────────────────────────────────────────────
static char keys[CMD_COUNT][32];
static char preset[32];
static bool keys_loaded;

static void keys_stale(void *user) { (void)user; keys_loaded = false; }
static void keys_load(void) {
    static bool listening;
    if (keys_loaded && !strcmp(preset, cfg.keys)) return;
    if (!listening) settings_on_change(keys_stale, NULL);
    listening = keys_loaded = true;
    snprintf(preset, sizeof preset, "%s", cfg.keys);
    for (int c = 1; c < CMD_COUNT; c++) {
        const Entry *e = &table[c];
        const char *k = str_eq(preset, "gmail") ? e->gmail : str_eq(preset, "vim") ? e->vim : NULL;
        char name[64];
        snprintf(name, sizeof name, "key.%s", e->slug);
        const char *own = setting_get(name);
        snprintf(keys[c], sizeof keys[c], "%s", own ? own : k ? k : e->info.key);
    }
}
const char *cmd_key(Cmd c) {
    if (c <= CMD_NONE || c >= CMD_COUNT) return NULL;
    keys_load();
    return keys[c][0] ? keys[c] : NULL;
}
// combo "": no shortcut; NULL: back to the preset. A combo that belonged to another command moves here
void cmd_set_key(Cmd c, const char *combo) {
    if (c <= CMD_NONE || c >= CMD_COUNT) return;
    keys_load();
    char name[64];
    if (combo && *combo) {
        for (int i = 1; i < CMD_COUNT; i++) {
            if (i == (int)c || !str_ieq(keys[i], combo)) continue;
            snprintf(name, sizeof name, "key.%s", table[i].slug);
            setting_set(name, "");
        }
    }
    snprintf(name, sizeof name, "key.%s", table[c].slug);
    setting_set(name, combo);
    keys_loaded = false;
}

// "ctrl+shift+z" as people read it: "Ctrl Shift Z"
const char *key_text(const char *combo) {
    static const char *const nice[][2] = {
        {"delete", "Del"}, {"esc", "Esc"}, {"enter", "Enter"}, {"space", "Space"}, {"backspace", "Backspace"}, {"tab", "Tab"},
        {"left", "Left"}, {"right", "Right"}, {"up", "Up"}, {"down", "Down"}, {"=", "+"}, {"-", "−"},
    };
    if (!combo || !*combo) return "";
    Buf b = {0};
    const char *p = combo;
    while (*p) {
        size_t n = strcspn(p, "+ ");
        if (!n) n = 1;
        if (b.n) buf_ch(&b, ' ');
        const char *word = NULL;
        for (int i = 0; i < COUNT(nice); i++) if (strlen(nice[i][0]) == n && !strncmp(p, nice[i][0], n)) word = nice[i][1];
        if (word) buf_str(&b, word);
        else {
            char c = p[0];
            buf_ch(&b, c >= 'a' && c <= 'z' ? (char)(c - 32) : c);
            buf_add(&b, p + 1, n - 1);
        }
        p += n;
        if ((*p == '+' || *p == ' ') && p[1]) p++;
    }
    char *out = arena_strndup(&app.ui->frame, b.p, b.n);
    buf_free(&b);
    return out;
}
static const char *why_not(Cmd c);
const char *cmd_tip(Cmd c) {
    const char *k = cmd_key(c), *no = why_not(c);
    if (no) { // the button is grey: what it is, and why not
        const char *why = arena_printf(&app.ui->frame, "%s", no);
        return arena_printf(&app.ui->frame, "%s\n%s", cmd_label(c), why);
    }
    return k ? arena_printf(&app.ui->frame, "%s|%s", cmd_label(c), key_text(k)) : cmd_label(c);
}

bool files_given(int n) {
    if (n < 0 && app.ui) ui_toast(app.ui, tr("Your desktop has no file dialog. Drag the file into the window instead."), NULL, NULL, NULL);
    return n > 0;
}
// A letter being written is in front: whatever part of it has the keyboard, single keys never mean the mail behind it
bool letter_in_front(void) {
    for (int i = 0; i < app.composers.n; i++) {
        const Composer *c = app.composers.v[i];
        if (!c->dead && !c->win && c->ui == app.ui && c->place != PLACE_TAB && !c->squeezed && compose_front(app.composers.v[i])) return true;
    }
    return false;
}
static bool plain(const char *combo) { return !str_starts(combo, "ctrl+") && !str_starts(combo, "alt+") && !(combo[0] == 'f' && combo[1] >= '1' && combo[1] <= '9'); }
// While one types repeats come through to here: asked of the key that is acted on, others may have arrived since
static void run_key(Cmd c) {
    int n;
    const Event *e = ui_events(app.ui, &n);
    bool walk = false, repeating = false;
    for (int i = 0; i < n; i++) if (e[i].type == EV_KEY && e[i].down) repeating = e[i].repeat;
    for (int i = 0; i < COUNT(walks); i++) walk |= walks[i] == c;
    if (!repeating || walk) cmd_run(c);
}
static void chosen_anew(void);
static bool of_letters(int c) { // it is about the list, or the letter that is open
    return table[c].flags & NEEDS_MAIL || (c >= CMD_NEXT && c <= CMD_SELECT_ALL) || (c >= CMD_FIND && c <= CMD_ZOOM_RESET) || c == CMD_MARK_ALL_READ;
}
static void run_keys(bool over) { // over: the letters lie under something, and hear nothing
    UI *ui = app.ui;
    chosen_anew();
    if (app.locked || app.setup_open || app.settings_open || app.shortcuts_open) return;
    if (app.palette_open) return;
    keys_load();
    bool writing = letter_in_front();
    for (int c = 1; c < CMD_COUNT; c++) {
        if ((writing && plain(keys[c])) || (over && of_letters(c))) continue;
        if (c == CMD_BACK) continue; // Esc comes last: overlays and fields have the first claim
        if (keys[c][0] && ui_shortcut(ui, keys[c])) { run_key((Cmd)c); return; }
    }
    for (int i = 0; i < COUNT(also); i++) if (!(over && of_letters(also[i].cmd)) && !(writing && (also[i].cmd == CMD_TRASH || plain(also[i].key))) && ui_shortcut(ui, also[i].key)) { run_key(also[i].cmd); return; }
    if (keys[CMD_BACK][0] && !over && !writing && !ui_typing(ui) && ui_shortcut(ui, keys[CMD_BACK])) cmd_run(CMD_BACK);
}

void commands_keys(void) { run_keys(false); }
void commands_keys_over(void) { run_keys(true); }

Cmd cmd_undo_key(void) { // for a card that lies over everything, where commands_keys gets nothing: 0, or what was pressed
    static const Cmd both[] = {CMD_UNDO, CMD_REDO};
    if (ui_typing(app.ui)) return CMD_NONE;
    keys_load();
    for (int i = 0; i < COUNT(both); i++) if (keys[both[i]][0] && ui_shortcut(app.ui, keys[both[i]])) return both[i];
    for (int i = 0; i < COUNT(also); i++) if ((also[i].cmd == CMD_UNDO || also[i].cmd == CMD_REDO) && ui_shortcut(app.ui, also[i].key)) return also[i].cmd;
    return CMD_NONE;
}

// ── What a command acts on ──────────────────────────────────────
static int only_row; // set while a row's own button or menu runs a command
static bool by_thread(void) { return app_lent() ? !window_letter() : app.query.threads; } // a window of its own stays what it was opened as
// Where the ring stands is what the keys mean, also when another letter is open beside it
static int row_here(void) {
    if (app_lent()) return window_letter() ? window_letter() : app.thread;
    return list_ringed() ? list_ringed() : by_thread() && app.thread ? app.thread : app.cursor;
}
// Many are chosen: what all of them allow is asked once, not by every button in every frame
static bool enabled_now(Cmd c);
static const char *label_now(Cmd c);
static const char *why_asked(Cmd c);
static struct { u64 key; bool on_known, on, why_known, no; const char *label; char why[400]; } known[CMD_COUNT];
static struct { u64 key; const int *v; int n, first, last; } chosen; // the sum of what is chosen, made once a frame; key 0: to be made anew
static void chosen_anew(void) { chosen.key = 0; } // a frame has ended, or something is about to be done
static bool looking; // only to show it: what is done asks anew
static u64 many_key(void) { // 0: few, nothing is kept
    if (only_row || app_lent() || app.selected.n < 200) return 0;
    const int n = app.selected.n, *v = app.selected.v;
    if (!chosen.key || chosen.v != v || chosen.n != n || chosen.first != v[0] || chosen.last != v[n - 1]) {
        chosen = (typeof(chosen)){.v = v, .n = n, .first = v[0], .last = v[n - 1]};
        chosen.key = hash_bytes(v, (size_t)n * sizeof *v, 1) | 1;
    }
    const u64 at[] = {mail_version(), (u64)app.view, (u64)app.query.box, (u64)app.query.label, app.query.threads, (u64)app.thread, (u64)app.cursor, hash_str(app.search), hash_str(cfg.language)};
    return hash_bytes(at, sizeof at, chosen.key) | 1;
}
static bool kept(Cmd c) { // known[c] holds for what is chosen now
    const u64 key = c > CMD_NONE && c < CMD_COUNT && table[c].flags & NEEDS_MAIL ? many_key() : 0;
    if (key && known[c].key != key) known[c].key = key, known[c].on_known = known[c].why_known = false, known[c].label = NULL;
    return key != 0;
}

static bool in_role(const Email *e, Role role) {
    for (int i = 0; i < e->boxes.n; i++) {
        Mailbox *b = box_get(e->boxes.v[i]);
        if (b && b->role == role) return true;
    }
    return false;
}
static bool in_box(const Email *e, int box) {
    for (int i = 0; i < e->boxes.n; i++) if (e->boxes.v[i] == box) return true;
    return false;
}
static bool whole_row(Cmd c) { return c == CMD_READ || c == CMD_TOGGLE_READ || c == CMD_MUTE || c == CMD_LABEL; }
// The letters of one row that belong to where we are: archiving a conversation
// in the inbox must not move the answers out of Sent
static void add_row(int row, Cmd c, int *out, int *n, int max) {
    if (!by_thread()) {
        if (*n < max && email_get(row)) out[(*n)++] = row;
        return;
    }
    Thread *t = thread_get(row);
    if (!t) return;
    int from = *n;
    bool everything = whole_row(c);
    for (int i = 0; i < t->emails.n && *n < max; i++) {
        Email *e = email_get(t->emails.v[i]);
        if (!e) continue;
        bool here = app.query.box > 0 ? in_box(e, app.query.box) : !in_role(e, ROLE_SENT) && !in_role(e, ROLE_DRAFTS) && !in_role(e, ROLE_TRASH);
        if (everything || here) out[(*n)++] = e->id;
    }
    if (*n == from) for (int i = 0; i < t->emails.n && *n < max; i++) out[(*n)++] = t->emails.v[i];
}
static bool being_written(int email) {
    for (int i = 0; i < app.composers.n; i++) if (!app.composers.v[i]->dead && app.composers.v[i]->d.draft_email == email) return true;
    return false;
}
// Where no mailbox is meant (All mail, a search, Starred, a label) deleting takes whole conversations, one's own letters
// too: what stayed would keep the row there. Not what waits to be sent, nor a draft that is open
int whole_targets(int n, int **emails) {
    if (!n || !by_thread() || mailbox_meant()) return n;
    Vec(int) threads = {0};
    int max = 0, k = 0, last = 0;
    int *of = xmalloc((size_t)n * sizeof *of); // there may be 100,000
    for (int i = 0; i < n; i++) { rows_ahead(*emails, i, n, false); const Email *e = email_get((*emails)[i]); of[i] = e ? e->thread : 0; last = MAX(last, of[i]); }
    bool *seen = xcalloc((size_t)last + 1, sizeof *seen);
    for (int i = 0; i < n; i++) {
        if (!of[i] || seen[of[i]]) continue;
        seen[of[i]] = true;
        const Thread *t = thread_get(of[i]);
        vec_push(&threads, of[i]), max += t ? t->emails.n : 0;
    }
    free(seen), free(of);
    int *all = arena_alloc(&app.ui->frame, (size_t)(max + 1) * sizeof(int));
    for (int i = 0; i < threads.n; i++) {
        rows_ahead(threads.v, i, threads.n, true);
        const Thread *t = thread_get(threads.v[i]);
        for (int j = 0; t && j < t->emails.n && k < max; j++) {
            const Email *e = email_get(t->emails.v[j]);
            if (!e || outbox_for(e->id).id || being_written(e->id) || (in_role(e, ROLE_TRASH) && !email_elsewhere(e, 0))) continue;
            all[k++] = e->id;
        }
    }
    vec_free(&threads);
    if (k) *emails = all;
    return k ? k : n;
}
static struct { u64 key; Vec(int) v, few; } letters_of[3]; // the letters of what is chosen: those that lie here, all of the conversations, what Delete takes. few: those that stand for all, made when somebody asks
static int targets_anew(Cmd c, int **emails);
int cmd_targets(Cmd c, int **emails) {
    const u64 key = looking ? many_key() : 0;
    if (!key) return targets_anew(c, emails);
    typeof(letters_of[0]) *k = &letters_of[c == CMD_TRASH && by_thread() && !mailbox_meant() ? 2 : whole_row(c)];
    if (k->key != key) {
        int *v, n = targets_anew(c, &v);
        k->v.n = 0;
        vec_room(&k->v, n + 1);
        memcpy(k->v.v, v, (size_t)n * sizeof *v);
        k->v.n = n, k->few.n = 0, k->key = key;
    }
    *emails = k->v.v; // for looking: nobody writes into it, and it holds as long as the frame
    return k->v.n;
}
enum { FEW = 500 };
static int stand_for(int **v, int n) { // while it is only looked whether something may be done: some of them instead of 100,000 (574)
    for (int i = 0; looking && n > FEW && i < COUNT(letters_of); i++) {
        typeof(letters_of[0]) *k = &letters_of[i];
        if (*v != k->v.v || n != k->v.n) continue;
        if (!k->few.n) vec_room(&k->few, n), k->few.n = act_kinds(*v, n, k->few.v);
        if (k->few.n) return *v = k->few.v, k->few.n;
    }
    return n;
}
static int targets_anew(Cmd c, int **emails) {
    int single[1] = {only_row ? only_row : row_here()};
    const int *rows = !only_row && app.selected.n ? app.selected.v : single;
    int count = !only_row && app.selected.n ? app.selected.n : single[0] ? 1 : 0, max = 0, n = 0;
    const bool threads = by_thread();
    for (int i = 0; i < count; i++) {
        rows_ahead(rows, i, count, threads);
        Thread *t = threads ? thread_get(rows[i]) : NULL;
        max += t ? t->emails.n : 1;
    }
    *emails = arena_alloc(&app.ui->frame, (size_t)(max + 1) * sizeof(int));
    for (int i = 0; i < count; i++) rows_ahead(rows, i, count, threads), add_row(rows[i], c, *emails, &n, max);
    return c == CMD_TRASH ? whole_targets(n, emails) : n;
}
int row_targets(int row, int **emails) {
    int was = only_row;
    only_row = row;
    for (int i = 0; i < app.selected.n; i++) if (app.selected.v[i] == row) only_row = 0;
    int n = cmd_targets(CMD_NONE, emails);
    only_row = was;
    return n;
}
int targets(int **emails) { return cmd_targets(CMD_NONE, emails); }

// The letter that an answer goes to: the newest one that is not a draft
static Email *target_email(void) {
    static struct { u64 key; int id; } last; // each command asks
    const u64 key = looking ? many_key() : 0;
    if (key && last.key == key) return email_get(last.id);
    int *v, n = targets(&v);
    Email *best = NULL;
    for (int i = 0; i < n; i++) {
        Email *e = email_get(v[i]);
        if (e && (!best || (best->flags & F_DRAFT && !(e->flags & F_DRAFT)) || (e->date >= best->date && !(e->flags & F_DRAFT)))) best = e;
    }
    if (key) last.key = key, last.id = best ? best->id : 0;
    return best;
}
static bool all_have(const int *v, int n, u32 flag) {
    for (int i = 0; i < n; i++) {
        rows_ahead(v, i, n, false);
        Email *e = email_get(v[i]);
        if (e && !(e->flags & flag)) return false;
    }
    return n > 0;
}
static bool any_has(const int *v, int n, u32 flag) {
    for (int i = 0; i < n; i++) {
        rows_ahead(v, i, n, false);
        Email *e = email_get(v[i]);
        if (e && e->flags & flag) return true;
    }
    return false;
}
int mailbox_meant(void) {
    if (app.search[0] || app.query.label) return 0;
    return app.query.box > 0 || app.query.box == SMART_ALL_INBOXES ? app.query.box : 0;
}
// Deleting these destroys at least one of them, and asks first: they lie in the trash, and that one nowhere else
static bool all_in_trash(const int *v, int n) {
    const Mailbox *b = box_get(MAX(mailbox_meant(), 0));
    const bool from_there = b && b->role == ROLE_TRASH;
    bool any = false;
    for (int i = 0; i < n; i++) {
        const Email *e = email_get(v[i]);
        if (!e) continue;
        const bool stays = email_elsewhere(e, 0) != 0;
        if (!in_role(e, ROLE_TRASH) || (stays && !from_there)) return false;
        any |= !stays;
    }
    return any;
}
// What Delete does with these letters: what lies in another mailbox too only leaves the one that is looked at.
// go: letters for the trash, out of `gone` rows, first is one of them; stay: only leave `from` and still lie in `in` (0: in several)
typedef struct { int rows, go, gone, first, stay, from, in; } Parting;
static Parting parting(const int *v, int n) {
    const int meant = mailbox_meant();
    Parting p = {0};
    for (int i = 0, last = 0, lost = 0; i < n; i++) {
        rows_ahead(v, i, n, false);
        const Email *e = email_get(v[i]);
        if (!e || outbox_for(e->id).id) continue; // what waits to be sent stays
        const int row = by_thread() ? e->thread : e->id;
        const Mailbox *inbox = meant == SMART_ALL_INBOXES ? box_role(e->account, ROLE_INBOX) : NULL;
        const int from = inbox ? inbox->id : meant, other = from > 0 && in_box(e, from) ? email_elsewhere(e, from) : 0;
        if (row != last) p.rows++, last = row;
        if (other) {
            p.in = !p.stay || p.in == other ? other : 0;
            p.from = from, p.stay++;
        } else {
            if (row != lost) p.gone++, lost = row;
            if (!p.go++) p.first = e->id;
        }
    }
    return p;
}
static bool here_is(Role role) {
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    return b && b->role == role;
}

static void why_shown(void *user) { (void)user; } // the message that says why nothing was done, or not with all
// ── What the owner of a shared mailbox allows ───────────────────
static bool only_to_read(const Mailbox *b) { return b && !b->may_add && !b->may_remove && !b->may_seen && !b->may_keywords; }
const char *may_not_text(const MayNot *no) {
    static char text[400];
    static const char *const roles[] = {[ROLE_INBOX] = "Inbox", [ROLE_ARCHIVE] = "Archive", [ROLE_TRASH] = "Trash", [ROLE_JUNK] = "Spam", [ROLE_SNOOZED] = "Snoozed"};
    const Mailbox *b = box_get(no->box);
    const char *who = sharer_name(account_get(no->account)), *box = b ? box_title(b->id) : "";
    if (no->why == MAY_NOWHERE) snprintf(text, sizeof text, tr("%s does not share %s with you."), who, no->role < COUNT(roles) && roles[no->role] ? tr(roles[no->role]) : "");
    else snprintf(text, sizeof text, only_to_read(b) ? tr("%s lets you only read “%s”.") : no->why == MAY_NOT_LEAVE ? tr("%s does not let you take letters out of “%s”.")
        : no->why == MAY_NOT_ENTER ? tr("%s does not let you put letters into “%s”.") : tr("%s does not let you mark letters in “%s”."), who, box);
    return text;
}
static bool deed_of(Cmd c, Deed *d) {
    switch (c) {
    case CMD_ARCHIVE: *d = DEED_ARCHIVE; return true;
    case CMD_TRASH: *d = DEED_DELETE; return true;
    case CMD_DELETE_FOREVER: *d = DEED_DESTROY; return true;
    case CMD_SPAM: *d = here_is(ROLE_JUNK) ? DEED_NOT_JUNK : DEED_JUNK; return true;
    case CMD_TO_INBOX: *d = here_is(ROLE_JUNK) ? DEED_NOT_JUNK : DEED_MOVE; return true;
    case CMD_MOVE: *d = DEED_MOVE; return true;
    case CMD_COPY: *d = DEED_COPY; return true;
    case CMD_SNOOZE: *d = DEED_SNOOZE; return true;
    case CMD_READ: case CMD_UNREAD: case CMD_TOGGLE_READ: *d = DEED_SEEN; return true;
    case CMD_STAR: case CMD_PIN: case CMD_LABEL: *d = DEED_FLAG; return true;
    case CMD_MUTE: *d = DEED_MUTE; return true;
    default: return false;
    }
}
static bool lent_account(int account) { const Account *a = account_get(account); return a && a->parent; }
// Those of the letters with which c may be done, in *out (frame arena), and why the others may not
static int may_do(Cmd c, const int *v, int n, int **out, MayNot *why) {
    Deed d;
    *why = (MayNot){0};
    *out = arena_alloc(&app.ui->frame, (size_t)(n + 1) * sizeof(int));
    for (int i = 0; i < n; i++) (*out)[i] = v[i];
    if (!n || !deed_of(c, &d)) return n;
    const Email *e = email_get(v[0]);
    if (e && c == CMD_MUTE && any_has(v, n, F_MUTED)) d = DEED_UNMUTE;
    int to = 0;
    if (e && lent_account(e->account) && c == CMD_TO_INBOX && d == DEED_MOVE) {
        if (!box_role(e->account, ROLE_INBOX)) { *why = (MayNot){n, MAY_NOWHERE, 0, e->account, ROLE_INBOX}; return 0; }
        to = SMART_ALL_INBOXES;
    }
    if (e && lent_account(e->account) && c == CMD_COPY) { // is there any that takes one?
        const Mailbox *no = NULL;
        bool any = false;
        for (int i = 0; i < box_count() && !any; i++) {
            const Mailbox *b = box_at(i);
            if (b->account != e->account || in_box(e, b->id)) continue;
            if (b->may_add) any = true; else no = b;
        }
        if (!any) { *why = (MayNot){n, MAY_NOT_ENTER, no ? no->id : e->boxes.n ? e->boxes.v[0] : 0, e->account, ROLE_NONE}; return 0; }
    }
    return act_allowed(d, *out, n, to, mailbox_meant(), why);
}
// What Delete can do with each of them (441): v has first those for the trash, then those that it can only destroy, since their owner
// keeps his trash to himself, then those that stay, and why
typedef struct { int *v, go, doomed; MayNot why; } Fate;
static Fate fate_of(const int *v, int n) {
    Fate f = {0};
    f.go = may_do(CMD_TRASH, v, n, &f.v, &f.why);
    if (!f.why.n) return f;
    const int left = n - f.go;
    int *rest = f.v + f.go, *some = arena_alloc(&app.ui->frame, (size_t)(left + 1) * sizeof(int)), k = 0, stay = 0, *w;
    for (int pass = 0, at = 0; pass < 2; pass++) for (int i = 0; i < left; i++) { // first those without a trash
        const Email *e = email_get(rest[i]);
        const Mailbox *b = e ? box_role(e->account, ROLE_TRASH) : NULL;
        const bool none = e && lent_account(e->account) && (!b || *b->jid == '#');
        if (none == !pass) some[at++] = rest[i], k += none;
    }
    MayNot no;
    f.doomed = k ? may_do(CMD_DELETE_FOREVER, some, k, &w, &no) : 0;
    for (int i = 0; i < k; i++) some[i] = w[i];
    for (int i = 0; i < left; i++) rest[i] = some[i];
    stay = left - f.doomed;
    f.why = (MayNot){0};
    if (stay) may_do(CMD_TRASH, rest + f.doomed, stay, &w, &f.why);
    return f;
}
// Delete destroys, and asks first: they lie in the trash, or their owner keeps his trash to himself. Never where one could go to the trash
bool letters_doomed(const int *v, int n) {
    if (!n || all_in_trash(v, n)) return n > 0;
    const Fate f = fate_of(v, n);
    return !f.go && f.doomed;
}
const char *stay_text(const MayNot *no) {
    return arena_printf(&app.ui->frame, "%s %s", no->n == 1 ? tr("One letter stays.") : arena_printf(&app.ui->frame, tr("%d letters stay."), no->n), may_not_text(no));
}
void letters_destroy(const int *v, int n) {
    int *w;
    MayNot no;
    const int may = may_do(CMD_DELETE_FOREVER, v, n, &w, &no);
    if (may) { ask_delete(w, may, no, no.n > 0); return; }
    toasts_gone(why_shown);
    if (no.n) ui_toast(app.ui, may_not_text(&no), NULL, why_shown, NULL);
}
bool letter_may(Cmd c, int email) {
    int *w;
    MayNot no;
    return may_do(c, &email, 1, &w, &no) > 0;
}
const char *cmd_why(Cmd c) { const char *no = why_not(c); return no ? arena_printf(&app.ui->frame, "%s", no) : NULL; }
const char *letter_why(Cmd c, int email) {
    int *w;
    MayNot no;
    return may_do(c, &email, 1, &w, &no) || !no.n ? NULL : arena_printf(&app.ui->frame, "%s", may_not_text(&no));
}
const char *box_why(int box) { // what its owner does not allow with the mailbox itself; NULL: nothing is forbidden
    const Mailbox *b = box_get(box);
    if (!b || !lent_account(b->account) || (b->may_rename && b->may_delete && b->may_seen && b->may_child)) return NULL;
    const char *who = arena_printf(&app.ui->frame, "%s", sharer_name(account_get(b->account)));
    return arena_printf(&app.ui->frame, only_to_read(b) ? tr("%s lets you only read “%s”.") : tr("%s does not let you change “%s” itself."), who, box_title(box));
}
static const char *why_not(Cmd c) { // NULL: the rights are not what is in the way
    if (c != CMD_MARK_ALL_READ && !(table[c].flags & NEEDS_MAIL)) return NULL;
    if (!kept(c)) return why_asked(c);
    if (!known[c].why_known) {
        const bool was = looking; // cmd_enabled asks this too
        looking = true;
        const char *no = why_asked(c);
        looking = was;
        known[c].why_known = true, known[c].no = no;
        if (no) snprintf(known[c].why, sizeof known[c].why, "%s", no);
    }
    return known[c].no ? known[c].why : NULL;
}
static const char *why_asked(Cmd c) {
    int *v, n = cmd_targets(c, &v), *w;
    const int all = n;
    MayNot no;
    const Mailbox *b = c == CMD_MARK_ALL_READ && app.query.box > 0 ? box_get(app.query.box) : NULL;
    if (b) return lent_account(b->account) && !b->may_seen ? may_not_text(&(MayNot){1, MAY_NOT_MARK, b->id, b->account, ROLE_NONE}) : NULL;
    if (looking && n > FEW && may_do(c, v, FEW, &w, &no)) return NULL; // it can be done with some of them: enough to offer it
    n = stand_for(&v, n);
    if (may_do(c, v, n, &w, &no) || !no.n || (c == CMD_TRASH && letters_doomed(v, n))) return NULL;
    if (n < all) no.n = all; // none of them may
    return may_not_text(&no);
}

static bool is_selected(int row) {
    for (int i = 0; i < app.selected.n; i++) if (app.selected.v[i] == row) return true;
    return false;
}
bool cmd_goes_at_once(Cmd c, int row) {
    if (c != CMD_ARCHIVE && c != CMD_SPAM && c != CMD_TRASH && c != CMD_TO_INBOX) return false;
    int was = only_row;
    only_row = is_selected(row) ? 0 : row;
    int *v, n = c == CMD_TRASH ? cmd_targets(c, &v) : 0;
    bool ok = cmd_enabled(c) && !(n && letters_doomed(v, n));
    only_row = was;
    return ok;
}
bool cmd_enabled(Cmd c) {
    if (!kept(c)) return enabled_now(c);
    if (!known[c].on_known) looking = true, known[c].on = enabled_now(c), known[c].on_known = true, looking = false;
    return known[c].on;
}
const char *cmd_label(Cmd c) {
    if (!kept(c)) return label_now(c);
    if (!known[c].label) looking = true, known[c].label = label_now(c), looking = false;
    return known[c].label;
}
static const Query *shown_query(void) { app.query.search = app.search[0] ? app.search : NULL; return &app.query; }
static bool too_many(void) { return !only_row && app.selected.n > 1; }
static bool enabled_now(Cmd c) {
    if (c <= CMD_NONE || c >= CMD_COUNT) return false;
    if (table[c].flags & NEEDS_MAIL) {
        int *v;
        if (app.view != VIEW_MAIL || !targets(&v)) return false;
        Email *e = target_email();
        if (table[c].flags & ONE && too_many()) return false;
        if (c == CMD_LETTER_EVENT && !calendars_kept()) return false;
        if (c == CMD_UNSUBSCRIBE) return e && e->list_unsub;
        if (c == CMD_BLOCK) return e && e->from.n && !email_is_mine(e->from.v[0].email); // act_block would not, and "Blocked" would be said
        if (c == CMD_ARCHIVE && here_is(ROLE_ARCHIVE)) return false;
        if (c == CMD_TO_INBOX && !(e && !in_role(e, ROLE_INBOX) && !(e->flags & F_DRAFT) && !here_is(ROLE_SENT) && box_role(e->account, ROLE_INBOX))) return false;
        return !why_not(c);
    }
    switch (c) {
    case CMD_UNDO: return act_last() != NULL;
    case CMD_NEW_CONTACT: return contacts_kept();
    case CMD_NEW_EVENT: return calendars_kept();
    case CMD_OPEN: case CMD_SELECT: return app.view == VIEW_MAIL && app.cursor;
    case CMD_FIND: case CMD_ZOOM_IN: case CMD_ZOOM_OUT: case CMD_ZOOM_RESET: return app.view == VIEW_MAIL && app.thread;
    case CMD_SHARE: return share_here(&(ShareKind){0}) != 0;
    case CMD_MARK_ALL_READ: return app.view == VIEW_MAIL && mail_unread(shown_query()) && !why_not(c);
    default: return true;
    }
}

Cmd cmd_putting_away(void) { return here_is(ROLE_TRASH) || here_is(ROLE_JUNK) || here_is(ROLE_ARCHIVE) || here_is(ROLE_SNOOZED) ? CMD_TO_INBOX : CMD_ARCHIVE; }

// Words are marked in the letter that Reply would answer: then only they are quoted. The ring or the menu may mean another one
static bool reply_to_words(void) {
    if (only_row || !reader_has_selection()) return false;
    const Email *e = target_email();
    return e && e->thread == app.thread;
}
static const char *label_now(Cmd c) {
    int *v, n;
    switch (c) {
    case CMD_STAR: return n = cmd_targets(c, &v), any_has(v, n, F_STAR) ? tr("Remove star") : tr("Star");
    case CMD_PIN: return n = cmd_targets(c, &v), any_has(v, n, F_PINNED) ? tr("Unpin") : tr("Pin to the top");
    case CMD_MUTE: return n = cmd_targets(c, &v), any_has(v, n, F_MUTED) ? tr("Unmute conversation") : tr("Mute conversation");
    case CMD_TOGGLE_READ: return n = cmd_targets(c, &v), all_have(v, n, F_SEEN) ? tr("Mark as unread") : tr("Mark as read");
    case CMD_SPAM: return here_is(ROLE_JUNK) ? tr("Not spam") : tr("Report spam");
    case CMD_TRASH: return n = cmd_targets(c, &v), n = stand_for(&v, n), letters_doomed(v, n) ? tr("Delete for good") : tr("Delete");
    case CMD_ARCHIVE: return tr("Archive|verb");
    case CMD_REPLY: return reply_to_words() ? tr("Reply to the selection") : tr("Reply");
    case CMD_BLOCK: {
        Email *e = target_email();
        return e && e->from.n && is_blocked(e->from.v[0].email) ? tr("Unblock sender") : tr("Block sender");
    }
    default: return tr(cmd_info(c)->name);
    }
}

// ── Doing it ────────────────────────────────────────────────────
static Vec(int) held; // the letters a picker was opened for

// Remembers where to go before mail leaves the list, and goes there afterwards
typedef struct { int next, row; bool open, moves; } After; // row: the one that leaves, or the first of them
static After before_leaving(Cmd c) {
    int row = row_here(), open = !app.thread || app_lent() ? 0 : by_thread() ? app.thread : app.cursor;
    if (only_row && only_row == open) row = open; // its own button, while the ring stands elsewhere
    After a = {.moves = !only_row ? app.selected.n || row : only_row == row};
    a.row = only_row ? only_row : app.selected.n ? app.selected.v[0] : row;
    if (!cmd_leaves(c)) return (After){0};
    if (!a.moves) return a;
    a.open = open && (only_row || !app.selected.n ? row == open : is_selected(open));
    int dir = cfg.after_action == 1 ? -1 : 1;
    for (int pass = 0; pass < 2 && !a.next && by_thread() == app.query.threads; pass++, dir = -dir) // or the list has other rows than this window
        a.next = only_row || !app.selected.n ? list_neighbour(row, dir) : list_after_selection(row, dir);
    return a;
}
// The letter in front has left and this row follows. A draft is not opened by itself: it would take the keys that are meant
// for the list, and they would be written into it
static void open_next(int row) {
    if (opens_to_write(row_thread(row))) app.thread = 0;
    else open_thread(row_thread(row));
}
static void after_leaving(After a) {
    if (app_lent()) { app.thread = 0; letter_left(a.next); return; } // a letter's own window closes
    clear_selection();
    if (!a.moves) return;
    app.cursor = a.next ? a.next : list_has(a.row) ? a.row : 0; // in a search it may stay where it is
    if (!a.open) return;
    if (a.next && cfg.after_action != 2 && !shell_single()) open_next(a.next);
    else app.thread = 0;
}

// Where the cursor stood when mail left, by the action: undoing it leads back there. The address of an action's name
// is its identity (see toast_undo), the words beside it make sure
typedef struct { const char *name; char text[80]; int row; bool open, moved, threads; } Left;
static Left lefts[32];
static int next_left;
static void note_left(After a) {
    const char *name = act_last();
    if (!name || app_lent()) return;
    Left *l = &lefts[next_left];
    next_left = (next_left + 1) % COUNT(lefts);
    *l = (Left){.name = name, .row = a.row, .open = a.open, .moved = a.moves, .threads = by_thread()};
    snprintf(l->text, sizeof l->text, "%s", name);
}
static const Left *left_by(const char *name) {
    for (int i = 1; name && i <= COUNT(lefts); i++) {
        const Left *l = &lefts[(next_left - i + COUNT(lefts)) % COUNT(lefts)];
        if (l->name == name && l->threads == by_thread() && !strncmp(l->text, name, sizeof l->text - 1)) return l;
    }
    return NULL;
}

// ── What was done, with a way back ──────────────────────────────
// Only the newest action has a toast with a button, and the button takes back what stands beside it, nothing else.
// The same thing done again while the toast still stands is counted into it
static struct { Cmd cmd; int rows; Vec(const char *) names; double until; const char *many; char text[768]; } run_of; // names: of the actions, the newest last; text: what the toast says
static const char *shortened(const char *s, int most) {
    int n = (int)strlen(s), cut = n;
    if (n > most) for (cut = most; cut > 0 && (s[cut] & 0xC0) == 0x80;) cut--;
    while (cut < n && cut > 0 && s[cut - 1] == ' ') cut--;
    return cut < n ? arena_printf(&app.ui->frame, "%.*s…", cut, s) : s;
}
static const char *short_text(const char *s) { return shortened(s, 60); } // of a subject, to stand in a sentence
static const char *and_then(const char *one, const char *next) { // two sentences; the first may end in a subject that asks something
    const size_t n = strlen(one);
    const bool ends = n && (strchr(".!?", one[n - 1]) || (n > 2 && str_eq(one + n - 3, "…")));
    return arena_printf(&app.ui->frame, ends ? "%s %s" : "%s. %s", one, next);
}
// What was said when an action was done, by its name as in lefts: undoing and doing it again repeat the same words
static struct { const char *name; char text[400]; } saids[32];
static int next_said;
static const char *said_of(const char *name) {
    for (int i = 0; name && i < COUNT(saids); i++) if (saids[i].name == name) return *saids[i].text ? saids[i].text : name;
    return NULL;
}
static void go_through_time(bool back);
static int came; // so many actions were taken back by it
static NotBack lost; // of what the last button or key was to bring back
static const char *and_lost(const char *said) { // and what of it did not come
    Arena *a = &app.ui->frame;
    const char *all[8] = {said};
    int n = said != NULL;
    if (lost.gone) all[n++] = lost.gone == 1 ? tr("One letter is no longer there.") : arena_printf(a, tr("%d letters are no longer there."), lost.gone);
    if (lost.stay) all[n++] = lost.stay == 1 ? tr("One letter stays where it is: it would lie in no mailbox.") : arena_printf(a, tr("%d letters stay where they are: they would lie in no mailbox."), lost.stay);
    if (lost.moved) all[n++] = lost.moved == 1 ? tr("One letter stays where it was moved meanwhile.") : arena_printf(a, tr("%d letters stay where they were moved meanwhile."), lost.moved);
    if (lost.events) all[n++] = lost.events == 1 ? tr("One event is no longer there.") : arena_printf(a, tr("%d events are no longer there."), lost.events);
    if (lost.people) all[n++] = lost.people == 1 ? tr("One contact is no longer there.") : arena_printf(a, tr("%d contacts are no longer there."), lost.people);
    if (lost.groups) all[n++] = lost.groups == 1 ? tr("One group of contacts is no longer there.") : arena_printf(a, tr("%d groups of contacts are no longer there."), lost.groups);
    if (lost.things) all[n++] = tr("It is no longer there.");
    for (int i = 1; i < n; i++) all[0] = i == 1 && said ? and_then(all[0], all[i]) : arena_printf(a, "%s %s", all[0], all[i]);
    return all[0];
}
static void undone_shown(void *user) { (void)user; }
static void undo_shown(void *user) {
    (void)user;
    int n = 0;
    lost = (NotBack){0}, came = 0;
    for (; run_of.names.n && act_last() == run_of.names.v[run_of.names.n - 1]; n++) run_of.names.n--, go_through_time(true);
    if (n > 1 && came && !run_of.names.n) { // one sentence for all that came back
        toasts_gone(undone_shown), toasts_gone(why_shown);
        ui_toast(app.ui, and_lost(arena_printf(&app.ui->frame, tr("Undone: %s"), run_of.text)), NULL, undone_shown, NULL);
    }
    run_of.names.n = 0;
}
static void toasts_drop(void) { toasts_gone(undo_shown), toasts_gone(undone_shown); }
void undo_check(void) { // something else was done since, or it was taken back: the button would not do what it says
    if (!run_of.names.n || act_last() == run_of.names.v[run_of.names.n - 1]) return;
    run_of.names.n = 0;
    toasts_gone(undo_shown);
}
// many has a %d for the number of rows; without it nothing is counted up
// and: a sentence that is only read here, not when it is undone
bool deed_refused(void) { // why nothing was done, or not with all of them
    const MayNot no = act_left_alone();
    if (!no.n || !app.ui) return false;
    toasts_gone(why_shown);
    ui_toast(app.ui, may_not_text(&no), NULL, why_shown, NULL);
    return true;
}
static void said_and(Cmd c, int rows, const char *one, const char *many, const char *and) {
    const char *name = act_last();
    if (!name) return;
    const MayNot left = act_left_alone();
    if (left.n) and = stay_text(&left);
    MayNot no;
    if (act_stuck(&no)) { // it cannot be taken back, so nothing offers that
        toasts_drop();
        run_of.names.n = run_of.rows = 0;
        ui_toast(cmd_leaves(c) && main_ui() ? main_ui() : app.ui, and_then(rows > 1 && many ? arena_printf(&app.ui->frame, many, rows) : one, may_not_text(&no)), NULL, why_shown, NULL);
        return;
    }
    bool goes_on = many && run_of.cmd == c && run_of.many == many && run_of.names.n && now_s() < run_of.until;
    if (!goes_on) run_of.names.n = run_of.rows = 0;
    if (goes_on && run_of.names.v[run_of.names.n - 1] == name) return; // it came to nothing
    run_of.cmd = c, run_of.many = many, run_of.until = now_s() + 6;
    run_of.rows += rows;
    vec_push(&run_of.names, name);
    toasts_drop();
    int slot = next_said;
    for (int i = 0; i < COUNT(saids); i++) if (saids[i].name == name) slot = i; // the place of one that is gone
    if (slot == next_said) next_said = (next_said + 1) % COUNT(saids);
    saids[slot].name = name;
    snprintf(saids[slot].text, sizeof saids[slot].text, "%s", rows > 1 && many ? arena_printf(&app.ui->frame, many, rows) : one);
    char *text = run_of.rows > 1 && many ? arena_printf(&app.ui->frame, many, run_of.rows) : (char *)one; // NOLINT: many is one of ours
    snprintf(run_of.text, sizeof run_of.text, "%s", text);
    ui_toast(cmd_leaves(c) && main_ui() ? main_ui() : app.ui, and ? and_then(text, and) : text, tr("Undo"), undo_shown, NULL); // a letter's own window closes with it
}
static void said(Cmd c, int rows, const char *one, const char *many) { said_and(c, rows, one, many, NULL); }
static void said_as(const char *words) { // when it is undone or done again it is called this; "": by its name, as that is then
    for (int i = 0; i < COUNT(saids); i++) if (saids[i].name && saids[i].name == act_last()) snprintf(saids[i].text, sizeof saids[i].text, "%s", words);
}
void toast_undo(void) { if (app.ui && act_last()) said(CMD_NONE, 0, act_last(), NULL); }
void toast_undo_and(const char *and) { if (app.ui && act_last()) said_and(CMD_NONE, 0, act_last(), NULL, and); }
void toast_undo_as(const char *words) { // while it is still going on; once it is taken back it is called by its name
    if (!app.ui || !act_last()) return;
    said(CMD_NONE, 0, words, NULL);
    said_as(""); // of an import fewer letters may come (act_imported)
}
void deed_said(const char *before) { if (act_last() != before) toast_undo(); else deed_refused(); }

static int held_from; // the mailbox the held ones were looked at in
static void hold_targets(Cmd c) {
    held_from = mailbox_meant();
    int *v, n = cmd_targets(c, &v);
    held.n = 0;
    for (int i = 0; i < n; i++) vec_push(&held, v[i]);
}
static After held_after;
bool held_gone(void) {
    for (int i = 0; i < held.n; i++) if (email_get(held.v[i])) return false;
    return held.n > 0;
}
static int held_account(void) { // whose mailboxes are offered: of the letters it was opened for, not of the one where the cursor stands
    for (int i = 0; i < held.n; i++) if (email_get(held.v[i])) return email_get(held.v[i])->account;
    return 0;
}
// Drafts do not go into the mailbox of another account by themselves. Trash and spam each account has for itself
static int strangers(int box, int **v) {
    const Mailbox *b = box_get(box);
    int n = 0;
    *v = arena_alloc(&app.ui->frame, (size_t)(held.n + 1) * sizeof(int));
    if (b->role == ROLE_TRASH || b->role == ROLE_JUNK) return 0;
    for (int i = 0; i < held.n; i++) if (email_get(held.v[i]) && email_get(held.v[i])->account != b->account && !act_crosses(held.v[i], box)) (*v)[n++] = held.v[i];
    return n;
}
const char *drafts_stay_text(void) { return tr("A draft goes to another account when you choose another sender in it."); }
static const char *strangers_text(int n) {
    return !n ? NULL : arena_printf(&app.ui->frame, "%s %s", n == 1 ? tr("One letter stays.") : arena_printf(&app.ui->frame, tr("%d letters stay."), n), drafts_stay_text());
}
static const char *place_text(int box) { // its name, and that of its account where some of the letters are of another one
    const Mailbox *b = box_get(box);
    const Account *a = account_get(b->account);
    bool cross = false;
    for (int i = 0; i < held.n; i++) cross |= act_crosses(held.v[i], box);
    const char *name = short_text(box_title(box));
    return !cross || !a ? name : arena_printf(&app.ui->frame, "%s (%s)", name, a->parent ? sharer_name(a) : a->name && *a->name ? a->name : a->email);
}
static void choose_rows(const int *v, int n) { // the rows of these letters, added to what is chosen
    for (int i = 0; i < n; i++) {
        const Email *e = email_get(v[i]);
        const int row = !e ? 0 : by_thread() ? e->thread : e->id;
        if (row && (!app.selected.n || app.selected.v[app.selected.n - 1] != row)) vec_push(&app.selected, row);
    }
}
static void picked_box(int box, void *user) {
    (void)user;
    if (!held.n || !box_get(box)) return;
    const char *before = act_last();
    int *v = NULL;
    const int n = strangers(box, &v);
    const char *place = place_text(box);
    act_move_from(held.v, held.n, box, held_from);
    if (act_last() == before) { if (!deed_refused() && n) ui_toast(app.ui, strangers_text(n), NULL, NULL, NULL); return; } // it lies there already, or may not go
    note_left(held_after);
    said_and(CMD_MOVE, 0, arena_printf(&app.ui->frame, tr("Moved to %s"), place), NULL, strangers_text(n));
    after_leaving(held_after);
    if (!app_lent()) choose_rows(v, n);
}
static void picked_copy(int box, void *user) {
    (void)user;
    if (!held.n || !box_get(box)) return;
    const char *before = act_last();
    int *v;
    const int n = strangers(box, &v);
    const char *place = place_text(box);
    act_copy(held.v, held.n, box);
    if (act_last() == before) { if (!deed_refused() && n) ui_toast(app.ui, strangers_text(n), NULL, NULL, NULL); return; }
    said_and(CMD_COPY, 0, arena_printf(&app.ui->frame, tr("Copied to %s"), place), NULL, strangers_text(n));
    if (n && !app_lent()) clear_selection(), choose_rows(v, n);
}
static void picked_time(i64 t, void *user) {
    (void)user;
    if (!held.n) return;
    const char *before = act_last();
    act_snooze(held.v, held.n, t);
    if (act_last() == before) { deed_refused(); return; }
    note_left(held_after);
    char when[160];
    time_short(when, sizeof when, t);
    if (t - (i64)time(NULL) > 6 * 86400) { // further off than a day of the week can say
        char day[96], clock[40];
        day_text(day, sizeof day, day_of(t, NULL, NULL), true);
        time_clock(clock, sizeof clock, t);
        snprintf(when, sizeof when, "%s, %s", day, clock);
    }
    said(CMD_SNOOZE, 0, arena_printf(&app.ui->frame, tr("Snoozed until %s"), when), NULL);
    after_leaving(held_after);
}
static Rect picker_place(Cmd c) { // under the button or the pointer, or in the middle for the keyboard
    UI *ui = app.ui;
    Rect button = !only_row ? reader_anchor(c) : (Rect){0};
    if (button.w > 0) return button;
    int n = 0;
    const AccessNode *v = only_row || !app.thread ? NULL : ui_access_nodes(ui, &n);
    const Rect in = reader_place();
    for (int i = 0; i < n; i++) // by key it opens where the button would have opened it
        if (str_eq(v[i].role, "button") && str_eq(v[i].name, cmd_label(c)) && v[i].r.x >= in.x && v[i].r.y < in.y + BAR_H && v[i].r.x < in.x + in.w) return v[i].r;
    if (only_row) return ui_here(ui);
    return rect(MAX(16, ui->w * .5f - 150), BAR_H, 1, 1);
}

static int save_bad;
static void save_look(void *user) { // "Saved" once it is
    if (exports_busy()) loop_timer(.1, save_look, user);
    else if (exports_bad() == save_bad && app.ui) ui_toast(app.ui, tr("Saved"), NULL, NULL, NULL);
}
static void saved_to(const char *path, void *user) {
    (void)user;
    char err[256] = "";
    if (!path || !held.n || !app.ui) return;
    save_bad = exports_bad();
    if (mail_export(held.v, held.n, path, held.n > 1, err)) save_look(NULL), saving_watch();
    else shell_error(err[0] ? err : tr("The file could not be written. Choose another folder."));
}
static void save_file(void) {
    hold_targets(CMD_SAVE_EML);
    Email *e = held.n ? email_get(held.v[0]) : NULL;
    if (!e) return;
    char name[120];
    snprintf(name, sizeof name - 8, "%.90s", e->subject && *e->subject ? e->subject : "letter");
    for (int i = (int)strlen(name); i > 0 && (name[i - 1] & 0xC0) == 0x80 && i >= 88; i--) name[i - 1] = 0; // no half characters at the cut
    for (char *p = name; *p; p++) if (*p == '/' || (u8)*p < 32) *p = '-';
    strcat(name, held.n > 1 ? ".mbox" : ".eml");
    portal_save_file(name, saved_to, NULL);
}

static void answer_here(int email, bool ok, int what, bool beside) {
    const Cmd c = (Cmd)what;
    Email *e = email_get(email);
    if (!e) return;
    Draft d = {0};
    if (e->flags & F_DRAFT) { // one goes on writing it; answered it cannot be
        if (ok && draft_from_email(email, &d)) compose_there(&d, beside);
        else shell_error(e->cut ? tr("This draft is very long and could not be loaded whole. It stays as it is.") : tr("This draft could not be loaded. Try again in a moment."));
        return;
    }
    if (ok && e->cut && c == CMD_REDIRECT) {
        shell_error(tr("This letter is very long and could not be loaded whole, so it cannot be forwarded like this. Forward it as an attachment."));
        return;
    }
    if (!ok && (c == CMD_FORWARD || c == CMD_REDIRECT)) { // cut short and without its files it would not be the letter
        shell_error(tr("This letter could not be loaded, so it cannot be forwarded now."));
        return;
    }
    switch (c) {
    case CMD_REPLY: draft_reply(e->id, false, NULL, &d); break;
    case CMD_REPLY_ALL: draft_reply(e->id, true, NULL, &d); break;
    case CMD_FORWARD: draft_forward(e->id, false, &d); letter_unpacked_along(e->id, &d); break;
    case CMD_FORWARD_FILE: draft_forward(e->id, true, &d); break; // the server puts the letter itself in
    default: // redirect: the letter as it is, to somebody else, answers go to the sender
        draft_forward(e->id, false, &d);
        d.redirect = true;
        free(d.subject);
        d.subject = xstrdup(e->subject);
        if (e->html) free(d.html), d.html = xstrdup(e->html);
        else free(d.html), d.html = NULL, free(d.text), d.text = xstrdup(e->text ? e->text : ""); // not with the head that Forward writes; of a mere file or a sealed letter no words at all
        addrs_free(&d.reply_to);
        addrs_copy(&d.reply_to, e->reply_to.n ? &e->reply_to : &e->from);
    }
    if (email_sealed(e) && c != CMD_REDIRECT) d.encrypt = true; // from the first word on, not only once it is sent
    compose_there(&d, beside);
}
static void answer(Cmd c) {
    const Email *e = target_email();
    if (e) when_here(e->id, c, answer_here);
}

static void make_rule(void) {
    Email *e = target_email();
    if (!e || !e->from.n) return;
    rule_from_sender(e->account, e->from.v[0].email);
    main_wanted();
}

static int own_account(void) {
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    Account *a = account_get(app.query.account ? app.query.account : b ? b->account : 0);
    if (a && a->parent) a = account_get(a->parent); // letters are written as oneself, not as who shares a mailbox
    if (!a) a = account_first();
    return a ? a->id : 0;
}
static int role_box(Role role) {
    int home = own_account();
    Mailbox *b = role == ROLE_INBOX && accounts_own() > 1 && app.query.box < 0 ? NULL : box_role(home, role);
    for (int i = 0; !b && role != ROLE_INBOX && i < account_count(); i++) b = account_at(i)->parent ? NULL : box_role(account_at(i)->id, role);
    return b ? b->id : role == ROLE_INBOX ? SMART_ALL_INBOXES : 0;
}
int cmd_box(Cmd c) {
    switch (c) {
    case CMD_GO_INBOX: return role_box(ROLE_INBOX);
    case CMD_GO_SENT: return role_box(ROLE_SENT);
    case CMD_GO_DRAFTS: return role_box(ROLE_DRAFTS);
    case CMD_GO_ARCHIVE: return role_box(ROLE_ARCHIVE);
    case CMD_GO_SNOOZED: return role_box(ROLE_SNOOZED);
    case CMD_GO_STARRED: return SMART_STARRED;
    case CMD_GO_ALL: return SMART_ALL_MAIL;
    default: return 0;
    }
}
static void go_to(Cmd c) {
    int box = cmd_box(c);
    if (box) go_box(box);
    else ui_toast(app.ui, tr("This account has no mailbox for that"), NULL, NULL, NULL);
}

static void go_back(void) {
    if (shell_drawer()) shell_drawer_set(false);
    else if (beside_shut()) return;
    else if (app.selected.n) clear_selection();
    else if (app.view != VIEW_MAIL) app.view = VIEW_MAIL;
    else if (app.search[0] && app.thread && app.thread == search_letter) search_close();
    else if (app.thread) app.thread = 0, list_focus();
    else if (app.searching || app.search[0]) search_close();
}

static void set_view(View v) {
    app.view = v;
    main_wanted();
    shell_drawer_set(false);
}

static void step(int dir) {
    int row = row_here();
    bool open = app.thread != 0;
    if (app_lent() && (by_thread() != app.query.threads || !list_has(row))) return; // the list has gone elsewhere: nothing comes after this one
    app.cursor = row;
    list_move(dir, false);
    if (!open || !app.cursor || app.cursor == row) return;
    if (window_letter()) window_letter_set(app.cursor);
    open_thread(row_thread(app.cursor));
}

static const char *subject_of(const Email *e) { return e->subject && *e->subject ? short_text(e->subject) : tr("(no subject)"); }
// Where the inboxes of several accounts stand together, each still has a trash of its own
static const char *trash_of(const Email *e) {
    const Account *a = app.query.box < 0 && accounts_own() > 1 ? account_get(e->account) : NULL;
    return !a ? NULL : a->name && *a->name ? a->name : a->email;
}
static const char *into_trash(const char *whose, const Email *e, int most) {
    const char *subject = e->subject && *e->subject ? shortened(e->subject, most) : tr("(no subject)");
    return whose ? arena_printf(&app.ui->frame, tr("Moved to the trash of %s: %s"), whose, subject) : arena_printf(&app.ui->frame, tr("Moved to the trash: %s"), subject);
}
// Said after Delete: what went into the trash, and what of it stayed where
static void parting_said(const Parting *p) {
    Arena *a = &app.ui->frame;
    const Email *e = email_get(p->first);
    if (!p->go || !e) { // nothing went: they were copies
        const char *from = arena_printf(a, "%s", box_title(p->from));
        said(CMD_DELETE_FOREVER, p->rows, p->rows > 1 || !p->in ? arena_printf(a, tr("Removed from %s. They are still in other mailboxes."), from)
            : arena_printf(a, tr("Removed from %s. It is still in %s."), from, box_title(p->in)), NULL); // a sentence of its own, not counted among those in the trash
        said_as(act_last());
        return;
    }
    const bool letters = !by_thread() || !mailbox_meant(); // from everywhere the whole conversation goes, and each letter counts, one's own too
    const char *many = letters ? tr("Moved %d letters to the trash") : tr("Moved %d conversations to the trash");
    const int count = letters ? p->go : p->gone;
    if (!p->stay) { said(CMD_TRASH, count, into_trash(trash_of(e), e, 60), many); return; }
    const char *in = p->in ? box_title(p->in) : NULL;
    const bool whole = p->rows == 1; // one conversation, and these are of it
    const char *stays = !in ? arena_printf(a, whole ? tr("%d letters of it are still in other mailboxes.") : tr("%d letters are still in other mailboxes."), p->stay)
        : p->stay == 1 ? arena_printf(a, whole ? tr("One letter of it is still in %s.") : tr("One letter is still in %s."), in)
        : arena_printf(a, whole ? tr("%d letters of it are still in %s.") : tr("%d letters are still in %s."), p->stay, in);
    const char *went = count > 1 ? arena_printf(a, many, count) : NULL; // NOLINT: many is one of ours
    for (int most = 60; !went; most -= 12) { // where there is little room the subject gives way, then whose trash it was: what stayed must not be cut off
        const char *one = into_trash(most > 12 ? trash_of(e) : NULL, e, most > 12 ? most : 36 + most);
        if (most <= -24 || ui_toast_fits(main_ui() ? main_ui() : app.ui, and_then(one, stays), tr("Undo"))) went = one;
    }
    said_and(CMD_TRASH, count, went, NULL, stays); // and its button takes back this one alone
}
void letter_trash(int email) {
    const char *before = act_last();
    act_left_alone();
    act_delete(&email, 1, mailbox_meant());
    deed_said(before);
}
void letters_trash(int *v, int n) {
    n = whole_targets(n, &v);
    int *w;
    MayNot no;
    const int may = may_do(CMD_TRASH, v, n, &w, &no); // first: it is what fills w
    const Parting p = parting(w, may);
    const char *before = act_last();
    act_left_alone();
    act_delete(v, n, mailbox_meant());
    if (act_last() != before) parting_said(&p); else deed_refused();
}
// A letter that still waits to be sent lies in Sent already, but it can only be taken back
static void take_back(void *user) { sent_take_back((int)(intptr_t)user); }
bool letters_wait(const int *v, int n) {
    for (int i = 0; i < n; i++) if (!outbox_for(v[i]).id) return false;
    if (n) toasts_gone(take_back), ui_toast(app.ui, outbox_for(v[0]).doubt ? tr("It may have arrived") : tr("Not sent yet"), n == 1 ? tr("Take back") : NULL, take_back, (void *)(intptr_t)outbox_for(v[0]).id);
    return n > 0;
}
// Once, to somebody who archives with the mouse and has a touchpad under the hand: there is a shorter way
static const char *swipe_hint(void) {
    static int by_mouse; // archived by the button of their row or its menu
    const bool left = cfg.swipe_left == CMD_ARCHIVE;
    const int fingers = shell_fingers();
    if (!fingers || (!left && cfg.swipe_right != CMD_ARCHIVE) || setting_get("hint.swipe")) return NULL;
    if (fingers < 2 && ++by_mouse < 3) return NULL;
    setting_set("hint.swipe", "known");
    if (fingers == 2) return NULL; // that was a swipe
    return left ? tr("Two fingers to the left do this too.") : tr("Two fingers to the right do this too.");
}
// Of each conversation the one letter that shows it as unread: the newest that lies here and came from somebody else. One's own
// answer in Sent would make the row bold, and no number in the sidebar says so
static int newest_here(int *v, int n) {
    int k = 0;
    for (int i = 0; i < n;) {
        const Email *e = email_get(v[i]);
        const int thread = e ? e->thread : 0;
        int best = 0, most = -1;
        for (; i < n && (e = email_get(v[i])) && e->thread == thread; i++) {
            const bool sent = in_role(e, ROLE_SENT) || in_role(e, ROLE_DRAFTS), here = app.query.box > 0 ? in_box(e, app.query.box) : !sent && !in_role(e, ROLE_TRASH);
            const int worth = here * 4 + !sent * 2 + !(e->from.n && email_is_mine(e->from.v[0].email));
            if (worth >= most) best = v[i], most = worth;
        }
        if (best) v[k++] = best; else i++;
    }
    return k;
}
static void run_mail(Cmd c) {
    int *v, n = cmd_targets(c, &v);
    if (!n || letters_wait(v, n)) return;
    int *w; // those that may: they are named and counted, the deed looks at all of them
    MayNot no;
    const int may = may_do(c, v, n, &w, &no);
    Email *first = email_get(may ? w[0] : v[0]);
    After after = before_leaving(c);
    int rows = !only_row && app.selected.n ? app.selected.n : 1, doomed = 0, *doom = NULL;
    act_left_alone();
    const char *before = act_last();
    Parting parts = {0};
    switch (c) {
    case CMD_ARCHIVE:
        if (!cmd_enabled(c)) return;
        act_archive_from(v, n, mailbox_meant());
        break;
    case CMD_TRASH:
        if (all_in_trash(v, n)) { letters_destroy(v, n); return; }
        const Fate f = fate_of(v, n);
        doomed = f.doomed, doom = f.v + f.go;
        if (!f.go && doomed) { ask_delete(doom, doomed, f.why, f.why.n > 0); return; }
        parts = parting(f.v, f.go);
        if (doomed) { // the others now, and about these it asks
            v = arena_alloc(&app.ui->frame, (size_t)(n + 1) * sizeof(int));
            for (int i = 0, k = 0; i < n; i++) if (i < f.go || i >= f.go + doomed) v[k++] = f.v[i];
            n -= doomed;
        }
        act_delete(v, n, mailbox_meant());
        break;
    case CMD_DELETE_FOREVER: letters_destroy(v, n); return;
    case CMD_SPAM: act_junk(v, n, !here_is(ROLE_JUNK)); break;
    case CMD_TO_INBOX:
        if (!cmd_enabled(c)) return;
        if (here_is(ROLE_JUNK)) act_junk(v, n, false); // and the filter learns from it
        else act_move_from(v, n, SMART_ALL_INBOXES, mailbox_meant()); // each into its own
        break;
    case CMD_READ: act_flag(v, n, F_SEEN, true); deed_refused(); clear_selection(); return;
    case CMD_UNREAD: case CMD_TOGGLE_READ: {
        bool seen = c == CMD_TOGGLE_READ && !all_have(v, n, F_SEEN);
        if (!seen && by_thread()) n = newest_here(v, n); // unread: one letter of each is enough
        act_flag(v, n, F_SEEN, seen);
        deed_refused();
        clear_selection();
        return;
    }
    case CMD_STAR: case CMD_PIN: {
        u32 flag = c == CMD_STAR ? F_STAR : F_PINNED;
        bool on = !any_has(v, n, flag);
        if (on && by_thread() && n > 1 && !app.selected.n) v[0] = v[n - 1], n = 1;
        act_flag(v, n, flag, on);
        deed_refused();
        return;
    }
    case CMD_MUTE: {
        bool on = !any_has(v, n, F_MUTED);
        act_mute(v, n, on);
        clear_selection();
        if (act_last() == before) { deed_refused(); return; }
        const char *one = arena_printf(&app.ui->frame, on ? tr("Muted: %s") : tr("Unmuted: %s"), subject_of(first));
        if (rows > 1) toast_undo();
        else said(c, rows, one, NULL);
        return;
    }
    case CMD_MOVE:
        hold_targets(c);
        held_after = after;
        pick_box(picker_place(c), held_account(), app.query.box, picked_box, NULL);
        pick_everywhere();
        return;
    case CMD_SNOOZE:
        hold_targets(c);
        held_after = after;
        pick_time(picker_place(c), here_is(ROLE_SNOOZED) ? tr("Snooze again until") : tr("Snooze until"), picked_time, NULL);
        return;
    case CMD_COPY:
        hold_targets(c);
        pick_box(picker_place(c), held_account(), app.query.box, picked_copy, NULL);
        pick_copies(), pick_everywhere();
        return;
    case CMD_LABEL: pick_label(picker_place(c)); return;
    case CMD_BLOCK: {
        if (!first || !first->from.n) return;
        const char *who = target_email()->from.v[0].email;
        bool on = !is_blocked(who);
        act_block(who, on);
        ui_toast(app.ui, arena_printf(&app.ui->frame, on ? tr("Blocked %s") : tr("Unblocked %s"), who), NULL, NULL, NULL);
        return;
    }
    default: return;
    }
    if (act_last() == before) { // nothing came of it: no toast, whose button would take back something else
        deed_refused();
        if (doomed) ask_delete(doom, doomed, (MayNot){0}, true);
        return;
    }
    note_left(after);
    if (rows > 1) { // what went is what is said (380)
        const int went = act_changed(w, may);
        rows = by_thread() ? 0 : went;
        for (int i = 0, last = 0; by_thread() && i < went; i++) { rows_ahead(w, i, went, false); const int t = email_get(w[i])->thread; rows += t != last, last = t; }
        if (went) first = email_get(w[0]);
    }
    if (c == CMD_TRASH) parting_said(&parts);
    else {
        const bool spam = c == CMD_SPAM && !here_is(ROLE_JUNK);
        const char *one = arena_printf(&app.ui->frame, c == CMD_ARCHIVE ? tr("Archived: %s") : spam ? tr("Moved to spam: %s") : tr("Moved to the inbox: %s"), subject_of(first));
        const char *many = !by_thread() ? c == CMD_ARCHIVE ? tr("Archived %d letters") : spam ? tr("Moved %d letters to spam") : tr("Moved %d letters to the inbox")
            : c == CMD_ARCHIVE ? tr("Archived %d conversations") : spam ? tr("Moved %d conversations to spam") : tr("Moved %d conversations to the inbox");
        said_and(c, rows, one, many, c == CMD_ARCHIVE && only_row ? swipe_hint() : NULL);
    }
    if (!doomed || only_row || !app.selected.n) after_leaving(after);
    else { // what it asks about stays chosen
        clear_selection();
        choose_rows(doom, doomed);
    }
    if (doomed) ask_delete(doom, doomed, (MayNot){0}, true);
}

// ── Back and forth ──────────────────────────────────────────────
static bool time_sure;
enum { LONG_KEY = 0x9a1 };
static void long_stop(void *user) { (void)user; act_long_stop(); }
static void long_tell(void *user) {
    (void)user;
    static const char *const WORDS[] = {"", "Importing contacts", "Deleting contacts", "Taking it back", "Doing it again"};
    float part = 0;
    int kind = 0;
    bool stopping = false, goes = act_long_goes(&part, &kind, &stopping);
    if (!app.ui) return;
    if (!goes) { ui_toast_progress(app.ui, LONG_KEY, NULL, 2); return; }
    ui_toast_progress_stop(app.ui, LONG_KEY, stopping ? tr("Stopping") : tr(WORDS[CLAMP(kind, 0, COUNT(WORDS) - 1)]), MIN(part, .99f), stopping ? NULL : tr("Stop"), long_stop);
    loop_timer(.1, long_tell, NULL);
}
void long_shown(void) { loop_timer(.25, long_tell, NULL); }
static void time_flipped(bool back, bool stopped, const char *name) {
    if (!app.ui) return;
    long_tell(NULL);
    if (stopped) { ui_toast(app.ui, tr("Stopped. Nothing was changed."), NULL, undone_shown, NULL); return; }
    toasts_drop();
    ui_toast(app.ui, and_lost(arena_printf(&app.ui->frame, back ? tr("Undone: %s") : tr("Redone: %s"), name)), NULL, undone_shown, NULL);
}
static void go_through_time(bool back) {
    const char *name = act_last();
    if (!time_sure && cal_undo_asks(back)) return;
    char what[768] = "";
    int row = by_thread() && app.thread ? app.thread : app.cursor, next = row ? list_neighbour(row, 1) : 0;
    if (!next && row) next = list_neighbour(row, -1);
    bool open = app.thread != 0;
    MayNot no;
    if (back && act_stuck(&no)) { // once it is said; the next time what was done before it is meant
        toasts_gone(why_shown);
        ui_toast(app.ui, may_not_text(&no), NULL, why_shown, NULL);
        act_forget(true);
        return;
    }
    const NotBack now = act_lost(back);
    lost.gone += now.gone, lost.stay += now.stay, lost.moved += now.moved, lost.things += now.things, lost.events += now.events, lost.people += now.people, lost.groups += now.groups;
    if (now.all) { // nothing would come back: that is said, and the next time what was done before it is meant
        toasts_drop();
        toasts_gone(why_shown);
        ui_toast(app.ui, and_lost(NULL), NULL, why_shown, NULL);
        act_forget(back);
        return;
    }
    if (act_flip_long(back, time_flipped)) { run_of.names.n = 0, long_shown(); return; } // very much: it goes on, and is said at the end
    if (!(back ? act_undo(what, sizeof what) : act_redo(what, sizeof what))) return;
    came++;
    toasts_drop();
    const char *words = said_of(back ? name : act_last());
    ui_toast(app.ui, and_lost(arena_printf(&app.ui->frame, back ? tr("Undone: %s") : tr("Redone: %s"), words ? words : what)), NULL, undone_shown, NULL);
    if (app.view != VIEW_MAIL || app_lent()) return;
    const Left *l = back ? left_by(name) : NULL;
    if (l && list_has(l->row)) { // it stands where it was, and so do we
        list_reveal(l->row);
        if (!l->moved) return; // done beside the letter that was open: that one stays
        clear_selection();
        app.cursor = l->row;
        if (l->open) open_thread(row_thread(l->row));
        else app.thread = 0;
    } else if (row && !list_has(row) && next) { // what was in front has left again
        app.cursor = next;
        if (open && !shell_single() && cfg.after_action != 2) open_next(next);
        else app.thread = 0;
    }
}
void undo_told(bool back) { lost = (NotBack){0}, time_sure = true, go_through_time(back), time_sure = false; }

// What a key would do is done only to what can be seen: a row that was scrolled away comes back first, with its ring
static bool out_of_sight(void) {
    if (only_row || app_lent() || app.selected.n) return false;
    const int row = row_here();
    if (!row || (app.thread && row_thread(row) == app.thread) || list_in_sight(row)) return false;
    list_focus();
    list_reveal(row);
    ui_repaint(app.ui);
    return true;
}
void cmd_run(Cmd c) {
    UI *ui = app.ui;
    chosen_anew();
    if (c <= CMD_NONE || c >= CMD_COUNT || app.locked) return;
    if (!ui && c != CMD_QUIT) return;
    if (c == CMD_FIND && (app.settings_open || app.setup_open || app.shortcuts_open)) return; // its field would lie behind them and take their Esc (348)
    if (app.view == VIEW_CALENDAR && calendar_command(c)) return;
    if (app.view == VIEW_CONTACTS && contacts_command(c)) return;
    if (table[c].flags & NEEDS_MAIL && !cmd_enabled(c)) {
        if (ui && app.view == VIEW_MAIL && table[c].flags & ONE && too_many()) ui_toast(ui, tr("This is for one conversation. Several are selected."), NULL, NULL, NULL);
        else if (ui && app.view == VIEW_MAIL && why_not(c)) toasts_gone(why_shown), ui_toast(ui, why_not(c), NULL, why_shown, NULL);
        return;
    }
    if (ui) ui_repaint(ui);
    undo_check();
    if (table[c].flags & NEEDS_MAIL && out_of_sight()) return;
    switch (c) {
    case CMD_COMPOSE: {
        if (app.view == VIEW_CALENDAR) { cmd_run(CMD_NEW_EVENT); return; }
        if (app.view == VIEW_CONTACTS) { cmd_run(CMD_NEW_CONTACT); return; }
        Draft d = {.account = own_account()};
        shell_drawer_set(false);
        compose_open(&d);
        return;
    }
    case CMD_REPLY: if (reply_to_words() && reader_command(c)) return; answer(c); return;
    case CMD_REPLY_ALL: case CMD_FORWARD: case CMD_FORWARD_FILE: case CMD_REDIRECT: answer(c); return;
    case CMD_UNDO: case CMD_REDO:
        if (c == CMD_UNDO && run_of.names.n > 1 && now_s() < run_of.until) { undo_shown(NULL); return; } // the key does what the button beside it does
        run_of.names.n = 0, lost = (NotBack){0};
        go_through_time(c == CMD_UNDO);
        return;
    case CMD_NEXT: step(1); return;
    case CMD_PREV: step(-1); return;
    case CMD_OPEN: list_open_cursor(); return;
    case CMD_BACK: go_back(); return;
    case CMD_SELECT: if (app.view == VIEW_MAIL && app.cursor && list_has(app.cursor)) list_select_toggle(app.cursor); return;
    case CMD_SELECT_ALL: if (app.view == VIEW_MAIL) list_select_all(); return;
    case CMD_SEARCH: set_view(VIEW_MAIL); if (shell_single()) app.thread = 0; search_open(); return;
    case CMD_PALETTE: app.palette_open = !app.palette_open; return;
    case CMD_SETTINGS: settings_open(app.settings_page); return;
    case CMD_SHORTCUTS: app.shortcuts_open = !app.shortcuts_open; return;
    case CMD_REFRESH: mail_sync_now(); ui_toast(ui, tr("Checking for mail"), NULL, NULL, NULL); return;
    case CMD_GO_INBOX: case CMD_GO_STARRED: case CMD_GO_SENT: case CMD_GO_DRAFTS: case CMD_GO_ARCHIVE: case CMD_GO_SNOOZED: case CMD_GO_ALL: go_to(c); return;
    case CMD_GO_MAIL: set_view(VIEW_MAIL); return;
    case CMD_GO_CALENDAR: set_view(VIEW_CALENDAR); return;
    case CMD_GO_CONTACTS: set_view(VIEW_CONTACTS); return;
    case CMD_THEME: cfg.theme = app_dark() ? 1 : 2; app_run.look = 0; settings_save(); app_theme_apply(); return;
    case CMD_SIDEBAR: app.sidebar_shown = !app.sidebar_shown; shell_drawer_set(!shell_drawer()); return;
    case CMD_PRINT:
        if (!reader_command(c) && target_email()) print_thread(target_email()->thread);
        return;
    case CMD_SAVE_EML: if (!(!app.selected.n && !only_row && reader_command(c))) save_file(); return;
    case CMD_SOURCE: case CMD_FIND: case CMD_ZOOM_IN: case CMD_ZOOM_OUT: case CMD_ZOOM_RESET: case CMD_UNSUBSCRIBE:
        if (only_row && row_thread(only_row) != app.thread) open_thread(row_thread(only_row));
        else if (!app.thread && c != CMD_FIND && app.cursor) open_thread(row_thread(app.cursor));
        reader_command(c);
        return;
    case CMD_NEW_WINDOW: if (target_email()) open_message_window(target_email()->thread, by_thread() ? 0 : target_email()->id); return;
    case CMD_MARK_ALL_READ: {
        const char *before = act_last();
        act_left_alone();
        if (app.query.box) mail_mark_read(shown_query()), deed_said(before);
        return;
    }
    case CMD_BESIDE: beside_toggle(); set_view(VIEW_MAIL); return;
    case CMD_LETTER_EVENT: {
        int *v;
        if (target_email()) { v = &target_email()->id; cal_event_from(v, 1, NULL); }
        return;
    }
    case CMD_NEW_EVENT: {
        if (beside_new_event()) return;
        i64 t = (i64)time(NULL);
        t += 3600 - t % 3600;
        set_view(VIEW_CALENDAR);
        event_editor_open(NULL, t, t + 3600);
        return;
    }
    case CMD_NEW_CONTACT: set_view(VIEW_CONTACTS); contact_editor_open(0, NULL, NULL); return;
    case CMD_RULE_FROM: make_rule(); return;
    case CMD_SHARE: { ShareKind kind; const int id = share_here(&kind); if (id) share_open(kind, id); return; }
    case CMD_QUIT: app_quit(); return;
    default: run_mail(c); return;
    }
}
const char *cmd_label_on(Cmd c, int row) {
    only_row = is_selected(row) ? 0 : row;
    const char *label = cmd_label(c);
    only_row = 0;
    return label;
}
bool cmd_enabled_on(Cmd c, int row) {
    only_row = is_selected(row) ? 0 : row;
    const bool on = cmd_enabled(c);
    only_row = 0;
    return on;
}
const char *cmd_tip_on(Cmd c, int row) {
    only_row = is_selected(row) ? 0 : row;
    const char *tip = cmd_tip(c);
    only_row = 0;
    return tip;
}
void cmd_run_on(Cmd c, int row) {
    only_row = is_selected(row) ? 0 : row;
    cmd_run(c);
    only_row = 0;
}

// ── Fuzzy matching, for the palette and the pickers ─────────────
// The words of the needle in any order, each found in the hay: best as the
// whole, then at the start of a word, then inside one, last as letters in order
// that begin a word ("mar" and "mr" both find "Mark as read"). 0: no match
static int word_score(const char *w, size_t n, const char *hay) {
    char needle[64];
    snprintf(needle, sizeof needle, "%.*s", (int)MIN(n, 63), w);
    int best = 0;
    for (const char *at = hay; (at = str_ifind(at, needle)); ) {
        int before = utf8_prev(hay, (int)(at - hay));
        const char *p = hay + before;
        bool starts = at == hay || !cp_is_word(utf8_next(&p, at));
        const char *after = at + n; // folding may change the length; only used for a bonus
        bool ends = (size_t)(hay + strlen(hay) - at) >= n && (!*after || *after == ' ');
        best = MAX(best, (starts ? 200 : 60) + (at == hay ? 60 : 0) + (ends ? 40 : 0));
        const char *skip = at;
        utf8_next(&skip, at + strlen(at));
        at = skip;
    }
    if (best || n < 2) return best;
    const char *a = needle, *ae = needle + strlen(needle), *h = hay, *he = hay + strlen(hay);
    u32 want = cp_lower(utf8_next(&a, ae));
    bool start = true, run = false;
    int score = 0;
    while (h < he) {
        u32 c = cp_lower(utf8_next(&h, he));
        if (c == want && (start || run)) {
            score += start ? 12 : 5;
            run = true;
            if (a >= ae) return score;
            want = cp_lower(utf8_next(&a, ae));
        } else run = false;
        start = !cp_is_word(c);
    }
    return 0;
}
int fuzzy(const char *needle, const char *hay) {
    int total = 1, words = 0;
    if (!hay) return 0;
    for (const char *p = needle ? needle : ""; *p; ) {
        size_t n = strcspn(p, " ");
        if (n) {
            int s = word_score(p, n, hay);
            if (!s) return 0;
            total += s;
            words++;
        }
        p += n + (p[n] == ' ');
    }
    if (words > 1) total /= words;
    if (words && str_istarts(hay, needle)) total += 100;
    return words ? MAX(1, total - (int)MIN(strlen(hay), 60) / 4) : 1;
}
