// What the main window's own files share with each other, and the few things
// other views need to fit into it.
#pragma once
#include "app/app.h"
#include "base/json.h"

// ── For every view that fills a column ──────────────────────────
#define BAR_H 52.0f        // height of the bar at the top of each column; icon buttons in it are 32 x 32
// Pixels to leave free at the left end of your top bar: the shell puts a back
// button or the sidebar button there when the window is narrow. Often 0.
float shell_lead(void);
float shell_tail(void);    // the same at the right end: the button of the calendar beside the mail stands there
Rect reader_place(void);   // where the open letter stands
bool reader_has_keys(void); // Tab led into the open letter
int shell_fingers(void);                 // 0: no touchpad was used yet; 2: the last thing that came was from the fingers on it, else 1
bool shell_single(void);   // one column: the open letter covers the list
bool proxy_unsure(void); // nobody can connect, for the desktop does not say whether there is a proxy: offer http_without_proxy
void shell_error(const char *text); // the banner over the columns; NULL takes it away

// Implemented by the views; commands.c and shell.c call them.
void reader_keys(void);           // while the letter has the focus; before commands_keys
bool reader_has_selection(void);         // words are marked in the open letter: Reply is about these
bool reader_command(Cmd c);   // CMD_FIND, CMD_SOURCE, CMD_ZOOM_*, CMD_UNSUBSCRIBE; true if handled
Rect reader_anchor(Cmd c);    // the button that ran c in this frame, or w 0
bool calendar_command(Cmd c); // keys while the calendar is showing
bool contacts_command(Cmd c);
// The middle of the sidebar belongs to the view that is showing: fill r (their
// own scrolling included) and leave the rest to the shell. It is also what the
// drawer shows in narrow windows, so the view itself needs no second column.
void calendar_sidebar(Rect r);   // the small month, the calendars
void contacts_sidebar(Rect r);   // everybody, favourites, the groups

// The calendar beside the mail: calendar_beside.c. In each frame of the mail beside_cut takes its place off r, then come the letters, then the rest
float beside_cut(Rect *r, float need);   // need: as much as the letters keep. How far it is out: 0 not at all, 1 stands
void beside_edge(Rect r, float need);    // to drag it wider. r as it was before the cut
void beside_drawer(Rect r);              // over the letters, where there is no room beside them: a layer of its own, with all the keys
void beside_button(Rect r);              // opens and closes it, at the right end of r
void beside_view(void);                  // what stands in it, and the cards that hang from it
void beside_away(void);                  // the mail is not what one looks at
void beside_toggle(void);                // from anywhere: in the mail the other way round, else it opens there
bool beside_wanted(void);                // it is open, or on its way
bool beside_shown(void);
bool beside_over(void);                  // it lies over the letters
float beside_seen(void);                 // how wide it stands beside them, 0: it does not
bool beside_shut(void);                  // when it lies over the letters. False: it did not
bool beside_has_keys(void);              // Tab led into it: the arrows are its own
void beside_imported(void);              // goes to what the last import brought
bool beside_new_event(void);             // in it, if it is there

// ── Inside the window ───────────────────────────────────────────
typedef struct {
    bool headless, hidden, quitting, tray;
    int w, h;
    float scale;
    int scheme;           // what the system prefers: 0, 1 dark, 2 light
    int look;             // of this run alone, from --theme: 1 light, 2 dark, 3 as the system; 0: as the settings say. A choice in the program ends it
    double start, input;  // when main began, the last input
    int tray_unread, idle_timer, frames;
} AppRun;
extern AppRun app_run;                   // app.c
void app_begin(bool demo, int argc, char **argv);
void app_end(void);
void second_start(int argc, char **argv, const char *token, void *user); // somebody started Fosta again
void frame_draw(void);                   // called for EV_FRAME
void app_theme_apply(void);              // after cfg.theme or the system scheme changed
bool app_dark(void);
void app_raise(const char *token);       // shows the window again
void app_close(void);                     // as if the window's close button was pressed; after this frame
void script_run(const char *path);       // the headless driver

void shell_reset(void);
// Our own title bar and edges, where the compositor draws none; takes the bar off r
bool shell_title(Rect *r, const char *title, void (*close)(void *user), void *user);
void shell_edges(Rect full);
bool shell_drawer(void);                 // the sidebar lies over the list
void shell_drawer_set(bool open);
bool shell_event(const Event *e);        // true: used up

void sidebar_rename(int box);
void sidebar_create(int account, int parent);

bool list_event(const Event *e);         // swipes and pull to refresh, before the widgets see them
int list_neighbour(int id, int dir);     // the row after (1) or before (-1), 0 at the end
void list_forget(void);
void rows_kind(void);                     // "Group letters into conversations" was switched: nothing stays chosen
int list_after_selection(int id, int dir); // the next row that is not selected
void list_move(int dir, bool extend);    // the keyboard cursor
void list_clean_up(void);                // at the end: files made for dragging
void list_stale(void);                   // the clock or the zone was changed
void list_focus(void);                   // the keyboard is in the list
int list_dragged(const int **v);         // the letters that are being dragged
void list_page(int dir);
void list_edge(int dir);
void list_open_cursor(void);
void list_select_toggle(int id);
void list_select_all(void);
void list_reveal(int id);
int list_ringed(void);                   // the row with the keyboard's ring, where that is another than the letter beside it: 0 else
bool list_will_say(int row);             // the list has the keyboard, and a screen reader hears of this row in a moment
bool list_empty(void);
bool list_in_sight(int id);                  // its row can be seen
bool list_has(int id);                   // the list shows this row
bool list_busy(void);                     // a row is under the fingers, or on its way out
float list_place(void);                  // how far it is scrolled
void list_place_set(float y);            // where the next mailbox that is shown begins
void list_top(void);
void list_menu_at(float x, float y);
void clear_selection(void);
void go_label(int label);
void ask_empty(int box);                  // trash or spam, after a question
void ask_delete(const int *emails, int n, MayNot stay, bool some); // stay: how many were chosen with them and stay, and why; some: more were chosen, so it says which one is meant
void ask_delete_box(int box);
void share_open(ShareKind kind, int id); // sharing.c: who else sees it. Nothing where may_share says no
void share_view(void);
void shared_sign(float x, float y);      // 14 x 14, beside what others see too
int share_here(ShareKind *kind);         // what CMD_SHARE would share where one is now; 0: nothing
const char *book_title(int book);        // of an address book of ours
void ask_delete_label(int label);
bool opens_to_write(int thread);         // it is a draft: open_thread puts it before the person as one
int row_thread(int id);                  // a row is a thread, or an email when conversations are off
// Whatever takes the words of a letter along waits until they are here: `then` is called once, before this returns if
// they are here already; ok false: they could not be loaded. Not called at all when the person has gone elsewhere meanwhile
typedef void (*WhenHere)(int email, bool ok, int what, bool beside); // beside: asked in a letter's own window
void when_here(int email, int what, WhenHere then);
void compose_there(Draft *d, bool beside); // beside: in a window next to the letter's own
void answers_flush(void);                  // before the end: answers from notifications that still wait for their letter
bool email_sealed(const Email *e);       // came encrypted: what answers it must not go out in the clear without a question
Email *row_email(int id);                // the newest one of a row
const char *role_title(Role role); // NULL: it has none
const char *box_title(int box);
Icon box_icon(int box);
int box_unread(int box);
int accounts_own(void);                  // without those that others share with us
Account *account_first(void);            // the first of our own, or NULL
void ask_new_key(void);                  // the key of our files is gone for good: begin new ones?
void account_dot(float cx, float cy, u32 color);

// Calendars and address books are read in a box, which may take seconds: a worker does it while the window goes on, and only then
// `then` runs, for which contacts_bring and cal_import have everything at hand. One request after the other. Files of other kinds
// alone are not waited for. `then` is not called any more when the program ends first
typedef void (*FilesFn)(char **paths, int n, void *user);
void files_read_into(int people, char **paths, int n, FilesFn then, void *user); // the same, and contacts go to this account
void files_read(char **paths, int n, FilesFn then, void *user); // copies the paths
int files_calendar(void);               // in `then`: where events from files without a calendar of their own went when it was asked for, not where they would go by now
bool files_reading(void);
void files_dropped(const char *uris, size_t n, int box); // shared.c: from another program onto a mailbox: letters go into it, calendars and contacts to theirs
bool files_given(int n);                 // what portal_open_files answered: false when there is nothing to do; says so when no dialog could be shown
bool letter_in_front(void);              // a letter that is being written has the keyboard, not the mail behind it
void commands_keys(void);                // runs shortcuts pressed in this frame
void commands_keys_over(void);           // for what lies over the letters: all but those that are about them
void long_shown(void);                       // something has begun that takes long (act_long_goes): how far it is, with Stop, as a message
void undo_told(bool back);                   // undoes, or does again, what cal_undo_asks has asked about
bool cal_undo_asks(bool back);               // calendar_change.c: guests would get a letter by it, so a question is open now, and nothing is done
Cmd cmd_undo_key(void);                      // Undo or Redo pressed over an open card, for cmd_run after it; 0: neither
void toast_undo_and(const char *and);   // toast_undo, and a sentence that is only read here; NULL: none
void toast_undo_as(const char *words);   // toast_undo with other words than the name of the action
const char *letters_said(int n, int box, bool done); // "Imported 3 letters into Inbox", or that they are on their way; n -1: very many. Frame arena
const char *cmd_slug(Cmd c);             // "reply-all": for scripts and the keys file
Cmd cmd_by_slug(const char *slug);
const char *key_text(const char *combo); // "ctrl+k" as people read it: "Ctrl K"; frame arena
const char *cmd_tip(Cmd c);              // "Archive|e"
const char *cmd_label(Cmd c);            // what it would do now: "Unstar", "Not spam"
const char *cmd_label_on(Cmd c, int row); // the same for one row
void cmd_run_on(Cmd c, int row);         // on one row of the list, whatever is selected
bool cmd_needs_mail(Cmd c);
Cmd cmd_putting_away(void);              // CMD_ARCHIVE, or CMD_TO_INBOX where letters lie that were put away already
int cmd_box(Cmd c);                      // the mailbox it goes to, or 0
bool cmd_leaves(Cmd c);                  // takes mail out of the list
bool cmd_goes_at_once(Cmd c, int row);   // and does so without asking anything first
int row_targets(int row, int **emails);  // the letters of a row, or of the selection it belongs to
void stuck_check(void);                  // shared.c: is there a letter that could not be sent
const char *letter_stuck(const OutItem *o); // state 2, in a few words
bool stuck_letter(OutItem *newest, int *n); // those the person has not seen yet, for the bar
void stuck_show(void);
void stuck_seen(void);
bool app_in_front(void);                 // the main window is there and has the keyboard
int mailbox_meant(void);                 // the mailbox that is looked at, SMART_ALL_INBOXES, or 0: a search, a label, All mail
int cmd_targets(Cmd c, int **emails);    // what c would act on; frame arena
bool letters_wait(const int *v, int n);  // they all wait to be sent: says so, and nothing else can be done with them
bool event_editor_unsaved(void);         // calendar_editor.c, contacts_edit.c: Esc would ask before it closes
bool contact_editor_unsaved(void);
// compose_keep.c: a form that is being filled in survives a crash and a logout, and comes back unsaved
typedef enum { FORM_EVENT, FORM_CONTACT, FORMS } FormKind;
typedef enum { FORM_LATER, FORM_OPENED, FORM_NOTHING } FormBack; // nothing: there is nothing in it that is not saved
void form_look(FormKind k);               // in each frame while it is open: what is new in it is written a moment later
void form_closed(FormKind k, bool saved);
void forms_keep(void);                    // at once: the window goes, or nobody can be asked any more
void forms_let_go(void);                  // somebody has said that they may be lost, and the program ends
void forms_end(void);                     // after the last change has been handed to the engine
void forms_back(void);                    // in each frame
char *event_form_text(void);              // calendar_editor.c: JSON, or NULL when nothing in it would be lost
FormBack event_form_back(const Json *o, bool late, const char **say); // late: do not wait for the server any longer; say: that it is back, for a message
char *contact_form_text(void);            // contacts_edit.c
bool event_form_open(void);
bool contact_form_open(void);
FormBack contact_form_back(const Json *o, bool late, const char **say);
void event_form_shut(void);              // without a word, and it stays on the disk
void contact_form_shut(void);
bool form_asleep(UI *ui, FormKind k, Rect r); // first in its dialog, which is r: it came back by itself, and nobody has turned to it yet. No key gets into it, and nothing in it may act
void saving_watch(void);                // a file is being written where the person chose (loop_save): should that take long, it is said
bool forms_unsaved(void);                // one of these, or something in the settings that cannot be saved yet
void ask_quit(void);                     // "Leave without saving?", once for all of them; yes ends the program
bool quit_asked(void);                    // it is open and has the keyboard
void view_quit_question(void);           // over the lock: it names nothing there
void sidebar_names_leave(void);          // a name that is being typed counts as if its field was left; Esc before that gave it up
void calendar_names_leave(void);
const char *sharer_name(const Account *a); // who shares it, in short: "ana"; valid until the next call
const char *may_not_text(const MayNot *no); // "ana lets you only read Look."; valid until the next call, also without a window
bool cmd_enabled_on(Cmd c, int row);     // of the letters of this row
const char *cmd_tip_on(Cmd c, int row);
const char *cmd_why(Cmd c);              // why it is grey, when that is for the rights in somebody else's mailbox; NULL: it is not. Frame arena, like the next two
const char *letter_why(Cmd c, int email);
const char *box_why(int box);
bool letter_may(Cmd c, int email);       // of this one letter, whatever is open or selected
const char *stay_text(const MayNot *no); // "2 letters stay. ana lets you only read “Look”."
void letters_destroy(const int *v, int n); // asks first, about those that may go
bool letters_doomed(const int *v, int n); // Delete destroys them, and asks first: they lie in the trash, or their owner keeps his to himself
void letter_trash(int email);            // this one alone, and says what became of it
bool deed_refused(void);                 // after an act_*: says why, when some or all of the letters were left alone
const char *drafts_stay_text(void);         // why a draft does not go into the mailbox of another account
Color ink_shown(u32 c);                      // the colour of an account or a mailbox, as it is seen on this ground
void deed_said(const char *before);      // after an act_* on letters, with act_last() from before it: what was done with Undo, or why nothing was
bool held_gone(void);                    // the letters that a list was opened for are not here any more
void letters_trash(int *v, int n);       // as Delete does it, and says what stayed where
void file_not_in(Buf *all, int files, const char *path, const char *err); // adds what is to be said of one that did not come in
int whole_targets(int n, int **emails);  // of the n letters to be deleted: whole conversations where no mailbox is meant
int fuzzy(const char *needle, const char *hay); // 0: no match; higher is better

extern int search_home, search_letter;   // the mailbox we came from, the letter that was open there
extern bool search_here;                 // only in that one
int row_of_thread(int thread);           // the row it has in the list, or 0
void search_open(void);                  // focus the field
void search_close(void);
float search_panel(void);                // the lower edge of what is offered under the field while one types, 0: nothing is
bool search_instead(const char **button); // nothing was found for the words, but they are a time or a person: what a button says that looks for that
void search_take_instead(void);
float search_strip(Rect r, int found, bool searching); // under the field: where it searches, saving it; returns its height
float search_part(Rect r, SearchPart part); // under it: what was not searched
void sidebar_name_saved(int smart);
void open_message_window(int thread, int letter); // letter 0: the whole conversation; else the window is about this one
void windows_close(void);
void reader_forget(void);                 // the mail is another one now, and its numbers begin anew: nothing that was open may be taken for a letter of it. Not in a frame
void windows_repaint(void);              // letters in windows of their own
void views_repaint(void);                // these and the main one, if it is there: when something comes back later
bool windows_open(void);
bool letter_window(int i, Window **w, UI **ui); // for scripts
bool app_lent(void);                     // `app` stands for a letter's own window during this frame
int window_letter(void);                 // then: the one letter it is about, or 0 for a whole conversation
void window_letter_set(int letter);      // it goes on to another one
void main_wanted(void);                  // what is being done there is meant for the main window
void main_in_front(void);                // it only comes to the front
UI *main_ui(void);                       // also while `app` is lent; NULL in the tray
void toasts_gone(void (*fn)(void *));    // in every window: the toasts that were given this fn
void notes_away(void);                  // and what the desktop still shows of it: who wrote, and about what (670)
void toasts_away(void);                 // every one of them: they name people, subjects and files, and the lock falls
void toast_gone(void (*fn)(void *), const void *user); // and this user: about one letter, say
void undo_check(void);                   // a toast whose action is no longer the last one loses its place
void letter_left(int next);
bool window_in_use(const UI *ui);        // the one that was typed or clicked in last: dialogs of the views show there
void window_used(const UI *ui, const Event *e);
void window_pressed(const UI *ui, const Event *e); // the part of it that a window needs which shows none of the views
u32 window_presses(void);                // how many keys and buttons there have been: the same number means that nothing was done since
bool window_last(const UI *ui);          // the last of them was in this window
bool ahead_takes(const UI *ui, const Event *e); // typed while the letter that was asked for is still being fetched: it goes into that one
bool lock_tail(const Event *e);           // lock.c: the rest of a passphrase that was being typed once more when it opened
bool setup_covers(void);                  // setup.c: the first sign-in fills the window, also when the account is there and only "Open the inbox" is left
double window_still(void);               // seconds since somebody pressed a key or a button
bool key_held(const UI *ui, const Event *e); // the repeat of a key that means a command: once is enough, leave it out
Image *drag_image(const char *text);      // what hangs from the pointer outside of the window; image_free it
const Image *stamp_image(const Addr *who, int px); // for notifications; valid until the next call
