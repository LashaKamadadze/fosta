// The application: what is open, and the views that draw it.
#pragma once
#include "app/settings.h"
#include "html/html.h"
#include "mail/mail.h"
#include "sys/sys.h"
#include "ui/edit.h"
#include "ui/ui.h"

typedef enum { VIEW_MAIL, VIEW_CALENDAR, VIEW_CONTACTS } View;
typedef struct App App;
typedef struct Composer Composer;

struct App {
    Window *win;
    UI *ui;
    View view;
    Query query;               // what the list shows
    char search[512];          // backs query.search
    int thread;                // open conversation, 0: none
    int cursor;                // keyboard position in the list, thread or email id
    Vec(int) selected;         // more than one: bulk actions
    bool searching, settings_open, palette_open, shortcuts_open, setup_open, sidebar_shown, locked;
    int settings_page;
    Vec(Composer *) composers; // docked in the window or in windows of their own
    bool demo;
};
extern App app;

// Commands: one table behind menus, shortcuts, the palette, swipes and hover actions
typedef enum {
    CMD_NONE, CMD_COMPOSE, CMD_REPLY, CMD_REPLY_ALL, CMD_FORWARD, CMD_FORWARD_FILE, CMD_REDIRECT, CMD_ARCHIVE, CMD_TRASH, CMD_DELETE_FOREVER,
    CMD_SPAM, CMD_READ, CMD_UNREAD, CMD_TOGGLE_READ, CMD_STAR, CMD_PIN, CMD_SNOOZE, CMD_MOVE, CMD_LABEL, CMD_MUTE, CMD_BLOCK, CMD_UNSUBSCRIBE,
    CMD_UNDO, CMD_REDO, CMD_NEXT, CMD_PREV, CMD_OPEN, CMD_BACK, CMD_SELECT, CMD_SELECT_ALL, CMD_SEARCH, CMD_PALETTE, CMD_SETTINGS,
    CMD_SHORTCUTS, CMD_REFRESH, CMD_GO_INBOX, CMD_GO_STARRED, CMD_GO_SENT, CMD_GO_DRAFTS, CMD_GO_ARCHIVE, CMD_GO_SNOOZED, CMD_GO_ALL,
    CMD_GO_MAIL, CMD_GO_CALENDAR, CMD_GO_CONTACTS, CMD_THEME, CMD_SIDEBAR, CMD_PRINT, CMD_SAVE_EML, CMD_SOURCE, CMD_FIND, CMD_ZOOM_IN,
    CMD_ZOOM_OUT, CMD_ZOOM_RESET, CMD_NEW_WINDOW, CMD_MARK_ALL_READ, CMD_NEW_EVENT, CMD_NEW_CONTACT, CMD_RULE_FROM, CMD_TO_INBOX, CMD_COPY, CMD_SHARE, CMD_BESIDE, CMD_LETTER_EVENT, CMD_QUIT, CMD_COUNT
} Cmd;
typedef struct { Cmd id; const char *name; Icon icon; const char *key; const char *words; } CmdInfo; // key: the default shortcut; words: more to search for
const CmdInfo *cmd_info(Cmd c);
const char *cmd_key(Cmd c);        // the shortcut in use, or NULL
void cmd_set_key(Cmd c, const char *combo);
bool cmd_enabled(Cmd c);
void cmd_run(Cmd c);               // on the selection, or the open conversation
int targets(int **emails);         // what a command would act on; frame arena

// ── Views, each in its own file ─────────────────────────────────
void view_shell(void);                    // shell.c: the whole window
void view_sidebar(Rect r);                // sidebar.c
void view_list(Rect r);                   // list.c
void view_reader(Rect r);                 // reader.c
void view_search(Rect r);                 // search.c: the field and its suggestions
void view_palette(void);                  // palette.c
void view_shortcuts(void);
void view_calendar(Rect r);               // calendar.c
void view_event_card(const CalEvent *e, bool said, Rect anchor); // also for invitations. said: it is the answer of a guest, as event_said knows it
void letter_unpacked_along(int email, Draft *d); // of a letter that is passed on: the files that were in winmail.dat, instead of it. reader_data.c
void event_editor_open(const CalEvent *e, i64 start, i64 end); // e NULL: new
void view_event_editor(void);
void view_contacts(Rect r);               // contacts.c
void contact_card_open(const char *email, const char *name, Rect anchor);
void view_contact_card(void);
void contact_editor_open(int contact, const char *email, const char *name);
void view_contact_editor(void);
void view_settings(void);                 // prefs.c
u32 accent_color(void);                   // the one that was chosen, for ui_set_accent; 0: post yellow
void settings_open(int page);             // PAGE_*
void demo_home_begin(void);               // the demo gets folders of its own (demo_home.c), before anything is read; the settings are to be loaded then
void demo_home_end(void);                 // they go, and what was read from them; the person's own settings are back
void settings_open_at(int page, const char *label); // with this setting in view; label: its English name, not copied
enum { PAGE_GENERAL, PAGE_LOOK, PAGE_ACCOUNTS, PAGE_WRITING, PAGE_READING, PAGE_NOTIFY, PAGE_RULES, PAGE_LABELS, PAGE_TEMPLATES, PAGE_VACATION, PAGE_KEYS, PAGE_PRIVACY, PAGE_ABOUT, PAGE_COUNT };
void view_setup(void);                    // setup.c: adding an account; the welcome
void view_lock(void);

// compose.c
Composer *compose_open(Draft *d);         // takes over what d owns
void compose_views(Rect area);            // the ones docked in the main window
bool compose_close_all(void);             // before quitting; drafts are saved
void compose_let_go(void);                // everything is to be deleted: the open letters go, and nothing of them is written any more
void compose_window_gone(void);          // before the main window's UI is freed: the letters docked in it go on without one

// shared.c
void open_thread(int thread);
void go_box(int box);
void do_search(const char *q);
void pick_box(Rect anchor, int account, int not_this, void (*fn)(int box, void *user), void *user); // a searchable list of the mailboxes of an account; 0: of all
void pick_everywhere(void);                // the picker just opened offers the mailboxes of the other accounts, too, each under its name
void pick_copies(void);                   // the picker just opened asks where a copy goes: neither to spam nor to the trash
void pick_label(Rect anchor);
void pick_time(Rect anchor, const char *title, void (*fn)(i64 t, void *user), void *user); // later today, tomorrow, ...
void view_pickers(void);
void toast_undo(void);                    // after an action: what happened, with Undo
void stamp_view(Rect r, const Addr *who, float cancel, i64 date); // with the photo of the contact who has this address
void contact_stamp(Rect r, const Addr *who, const Contact *c); // with the photo of this one, who may have no address, or share it with another
Icon file_icon(const char *type, const char *name);
Icon role_icon(Role r);
void preview_open(int email, int attachment); // preview.c: pictures, text, PDF
void view_preview(void);
void print_thread(int thread);            // print.c: PDF, then the print portal or lp
void app_notify(const Email *e);
void app_lock(void);                      // as soon as what was typed before it has arrived
void app_quit(void);
void app_quit_sure(bool nobody);         // without a question about forms: it was answered, or nobody can answer (logout)
