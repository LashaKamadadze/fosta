// The settings dialog: what its pages share.
// prefs.c           the frame, search, rows; the pages that are only rows
// prefs_accounts.c  accounts, identities, signatures
// prefs_rules.c     rules
// prefs_lists.c     labels, templates, vacation reply
// prefs_keys.c      shortcuts
// prefs_privacy.c   privacy, the lock
// prefs_pgp.c       encryption keys
// prefs_secrets.c   where passwords are kept
#pragma once
#include "app/shell.h"

// A page is a function that puts rows under each other. When something is
// searched for, every page runs and rows that do not match leave no trace, so
// the hits are the settings themselves, ready to use.
// Whose words a label is. OURS is translated, and the hint with it. NAMED is what somebody gave a name (a mailbox, an account, a
// label, a rule, a key), or is translated already: it is shown as it stands, and so is the hint. A mailbox called "Travel" is
// not „მოგზაურობა“ (429). The short names below take only a text that stands there in quotation marks; anything else does not
// compile, and whoever writes it has to say whose it is
typedef enum { OURS, NAMED } Whose;
typedef struct {
    float x, w, y;          // the column; y moves down
    Rect view;
    const char *needle;     // NULL unless searching
    int page;               // the one that is running
    const char *section, *section_hint;
    Whose section_of;
    bool section_shown, page_shown, first; // first: no line above the next row
    int hits;
    bool tight;             // rows of one line, close together
    const char *sub;        // a page inside this one has the title
} Prefs;
extern Prefs pf;

bool pref_searching(void);
int pref_field(Id id, Rect r, Buf *text, FieldOpt o); // ui_field, as the settings use it
void pref_name(Id id, Rect r, const char *name, const char *hint); // of what is at id, for a screen reader: what it is for, then an example or a remark (NULL: none)
void pref_section_as(Whose of, const char *title, const char *hint);   // hint may be NULL
// A label on the left, room for a control of width w on the right (below, when it is narrow or the hint gets long beside it).
// words: more to search for. False: it is not showing
bool pref_row_as(Whose of, const char *label, const char *hint, const char *words, float w, Rect *control);
bool pref_toggle_as(Whose of, const char *label, const char *hint, const char *words, bool *v);
bool pref_select_as(Whose of, const char *label, const char *hint, const char *words, const char *const *items, int n, int *v); // items already translated
bool pref_choice_as(Whose of, const char *label, const char *hint, const char *words, const char *const *items, int n, int *v); // side by side
bool pref_button_as(Whose of, const char *label, const char *hint, const char *words, Icon icon, const char *button, int flags); // button is ours
int pref_text_as(Whose of, const char *label, const char *hint, const char *words, Buf *text, const char *placeholder, float w); // FIELD_*
#define pref_section(title, ...) pref_section_as(OURS, "" title "", __VA_ARGS__)
#define pref_row(label, ...) pref_row_as(OURS, "" label "", __VA_ARGS__)
#define pref_toggle(label, ...) pref_toggle_as(OURS, "" label "", __VA_ARGS__)
#define pref_select(label, ...) pref_select_as(OURS, "" label "", __VA_ARGS__)
#define pref_choice(label, ...) pref_choice_as(OURS, "" label "", __VA_ARGS__)
#define pref_button(label, ...) pref_button_as(OURS, "" label "", __VA_ARGS__)
#define pref_text(label, ...) pref_text_as(OURS, "" label "", __VA_ARGS__)
void pref_drop(float top, void (*fn)(char **paths, int n, void *user)); // files of other programs may be dropped on what stands between top and pf.y
Rect pref_block(float h);                 // the whole width; not while searching
float pref_para(float x, float w, Type t, Color c, const char *s); // at pf.y, moves on; returns the height
void pref_note(const char *s);            // a paragraph in the second colour
void pref_gap(float h);
bool pref_back(const char *title);        // the head of a page inside a page; true: go back
bool pref_hit(Whose of, const char *label, const char *hint, const char *words); // does it match the search?

float pref_line(Type t);                  // height of a line of text
Type pref_fit(const char *s, float w, Type from, bool whole); // from, or the next smaller one in which s stands in w: whole, or at least each of its words
float pref_width(const char *const *items, int n); // of a select that shows any of them

// The eight stamp inks, for accounts, labels and mailboxes
extern const u32 pref_inks[8];
bool pref_swatches(Id id, float x, float y, u32 *color); // a row of them, 24 high; true: chosen
bool pref_swatch_button(Id id, Rect r, u32 *color);      // one, with the others in a popup

void pref_frame(Rect r, bool focused);    // of a text field that is not a ui_field
// A small rich text field that grows; true when it was changed in this frame
typedef struct Editor Editor;
bool pref_editor(Id id, Editor *e, Rect r, EditOpt o); // editor_view, as the settings use it: Esc leaves the text, as in pref_field. True: changed
bool pref_rich(Id id, Editor *e, float min_h, const char *name, const char *placeholder);
// A date, with a month to pick from
float pref_date_width(void);              // of its button
bool pref_date(Id id, Rect r, const char *name, i64 *day);

int pref_own_count(void);                 // accounts of one's own, without what others share
Account *pref_own_at(int i);
void page_accounts(void);
void page_rules(void);
void page_labels(void);
void page_templates(void);
void page_vacation(void);
void page_keys(void);
void page_privacy(void);
void rule_from_sender(int account, const char *email); // opens the editor with "if the sender is ..."
bool prefs_unfinished(void);              // something was typed that cannot be saved as it is, and prefs_leave would drop a rule
void prefs_unfinished_show(void);        // leads back to an identity that was set aside
bool rules_unfinished(void);
bool identity_unfinished(void);
void identity_unfinished_show(void);
void prefs_leave(void);                   // the dialog closes or the page changes: write what is waiting
void accounts_leave(void);
const char *account_lost(int id);          // a sentence: what is only here and goes with this account, 0: with all of them; "": nothing
void rules_leave(void);
void lists_leave(void);
void keys_leave(void);
void privacy_leave(void);
void pgp_section(void);                   // on the privacy page
bool pgp_page(void);                      // true while one key has the whole page
void pgp_leave(void);
void pgp_stale(void);                     // keys and certificates are read anew before they are shown
void pref_error(const char *s);           // a line in red under a form; NULL: nothing
void pref_password(const char *label, const char *hint, Id id, Buf *b, int *f);
bool pref_form(const char *go, bool can, bool *cancelled); // the buttons under it
void pref_wipe(Buf *b);                   // of a password

// prefs_secrets.c
typedef struct { bool known, busy, movable, stuck, gone; SecretStore store; SecretGuard guard; char why[768]; } Keeping;
const Keeping *keeping(void);             // asks in the background at first; repaints when it is known
void keeping_move(void);
const char *keeping_text(void);           // about one password, for the welcome; "" until known
void keeping_section(void);
// lock.c
bool lock_check(const char *pass);
void lock_set(const char *pass, FileDone done, void *user); // NULL or "" takes it away. It holds from now on, and after the next start when done says so (file_later)
// prefs.c
bool wipe_running(bool nobody);         // "Delete everything" is at work, and ends the program itself
// Letters, contacts and calendars of another program
void bring_choose(void);                 // a dialog for the files, then the next one
void bring_over(char **paths, int n);   // .ics, .vcf, .csv, .ldif, .eml, .msg, and mbox whatever its name: into a mailbox named like it; says what became of it
void import_row(void);
void export_to(const char *folder, void *user); // everything, each mailbox and calendar into a file of its own
// setup.c
void setup_dialog(void);                  // another account
void setup_again(int account);            // the password of this one
