// The text editor: one engine for a search field and for a rich letter.
#pragma once
#include "ui/ui.h"

typedef struct Editor Editor;

enum { ST_BOLD = 1, ST_ITALIC = 2, ST_UNDERLINE = 4, ST_STRIKE = 8, ST_CODE = 16, ST_LINK = 32, ST_SUP = 64, ST_SUB = 128 }; // sup and sub: never both
typedef enum { P_BODY, P_H1, P_H2, P_H3, P_BULLET, P_NUMBER, P_QUOTE, P_CODE, P_TABLE, P_IMAGE, P_RULE } ParaKind;
typedef struct { u32 flags; Color color, back; float size; const char *link; } CharStyle; // size 0, color 0: default
typedef struct { ParaKind kind; int level, align; } ParaStyle; // align -1, 0, 1

Editor *editor_new(bool rich);
u64 editor_number(const Editor *e);        // its own, which no other ever gets: for what comes later
Editor *editor_numbered(u64 number);       // NULL: it is gone
void editor_free(Editor *e);
void editors_leave(UI *ui); // ui goes: its editors may be shown in another one later
void editor_set_text(Editor *e, const char *text, int n);
// Understands what editor_html writes and common mail HTML. It is read in a process of its own (sys/box.h), which is waited
// for, but not for long. When it is late or fails, only the words are shown, with a line that says so; nothing can be changed then, and
// editor_html gives back what was set, until the rest has come (editor_version stays the same) or the person takes the words. So it is
// always true: nothing is lost
bool editor_set_html(Editor *e, const char *html, int n);
void editor_set_html_late(Editor *e, const char *html, int n); // for something long: waits for nothing, and shows nothing before it has come (or, if it does not, the words)
void editor_text(Editor *e, Buf *out);
void editor_html(Editor *e, Buf *out);     // clean HTML with inline styles; images as cid: or data:
// The line that says so for some editors that belong together, and its two buttons, which give the keyboard to `text`.
// Returns its height, 0 when there is nothing to say; draws only when draw. letter: what is in them will be sent
// In a letter nothing is said there while it is still being read, or the text would jump under the hand: see editor_late_foot
float editor_late_bar(UI *ui, Id id, Id text, Editor *const *v, int n, Rect r, bool letter, bool draw);
// Something was pasted, or a template put in, and only its words stand there: the rest is on its way; or it will not come, which is true
// once, for whoever sends or closes the letter and has to stop for it
void editor_late_foot(UI *ui, Id id, Editor *const *v, int n, Rect r); // that, at the lower edge of r, over what is there
bool editor_part_coming(const Editor *e);
bool editor_part_lost(Editor *e);
bool editor_only_words(Editor *e);         // where its looks were given up ("Remove them and edit"), what one sees is the text from now on
bool editor_late(const Editor *e);         // its looks have not been read (yet): a line above it says so, and has buttons
bool editor_empty(Editor *e);
u64 editor_version(Editor *e);             // changes with every edit
void editor_insert_text(Editor *e, const char *s, int n);
void editor_insert_html(Editor *e, const char *s, int n);
void editor_insert_image(Editor *e, const char *cid, const Image *im, int width);
void editor_insert_table(Editor *e, int rows, int cols);
void editor_insert_rule(Editor *e);
void editor_toggle(Editor *e, u32 flag);
void editor_set_color(Editor *e, Color text, Color back); // 0 keeps, 1 goes back to the default
void editor_set_size(Editor *e, float size);              // 0: the default
void editor_set_link(Editor *e, const char *url);         // NULL removes
void editor_set_para(Editor *e, ParaKind kind);           // again: back to body
void editor_indent(Editor *e, int by);
void editor_align(Editor *e, int align);
void editor_clear_format(Editor *e);
CharStyle editor_style(Editor *e);
ParaStyle editor_para(Editor *e);
void editor_select(Editor *e, int from, int to);          // byte offsets in the plain text
void editor_selection(Editor *e, int *from, int *to);
void editor_selected_text(Editor *e, Buf *out);
void editor_undo(Editor *e);
void editor_redo(Editor *e);
int editor_find(Editor *e, const char *needle, int from); // selects it; -1 if absent
void editor_replace_selection(Editor *e, const char *s);
// Spelling: called for each word when needed; false underlines it
void editor_set_spell(Editor *e, bool (*ok)(const char *word, int n, void *user), void *user);
void editor_set_markdown(Editor *e, bool on);             // "# ", "- ", "**bold**" as you type
// The word before the cursor, for completion (":smi", "@ana"); its caret in window coordinates
int editor_word_before(Editor *e, char *out, int max, Rect *caret);

typedef struct {
    const char *placeholder; Type type; bool readonly, single_line, password;
    bool secret;       // what stands here is a password, also while it is shown: it goes to no input method and into no selection by itself
    float line_height; // up to 4: times the size of the text; more: pixels; 0: as fits the type
    Color color;       // 0: the theme's text
    bool late_elsewhere; // the view shows editor_late_bar itself, for all the texts of one letter
    bool menu;         // a right click opens cut, copy, paste and the table commands; otherwise it only moves the cursor
} EditOpt;
// Draws and runs the editor in r (which it does not scroll). Returns the height it needs.
float editor_view(UI *ui, Id id, Editor *e, Rect r, EditOpt opt, bool *changed);
float editor_height(UI *ui, Editor *e, float width, EditOpt opt);

// ── More ────────────────────────────────────────────────────────
// Offsets count in what editor_text gives: paragraphs end with "\n", cells of one table row with "\t", a picture is
// U+FFFC, a rule is an empty paragraph. editor_plain is for people: list markers, "> ", addresses of links.
void editor_plain(Editor *e, Buf *out);
void editor_selected_html(Editor *e, Buf *out);
// Pixels for <img src="cid:…">; im is borrowed and must outlive the editor, NULL takes it away again.
// editor_insert_image borrows too when it has a cid; without one it keeps its own copy.
void editor_set_image(Editor *e, const char *cid, const Image *im);
// Pictures that carry their own bytes (data:), as they are pasted: hardly another program shows those. take gets each once and may write the cid under which
// it goes along with the letter; then the text names that
void editor_pictures_out(Editor *e, void (*take)(const char *mime, const void *p, size_t n, char cid[64], void *user), void *user);
void editor_set_open_link(Editor *e, void (*open)(const char *url, void *user), void *user); // ctrl+click on a link
bool editor_in_table(Editor *e);
int editor_table_menu(Editor *e, MenuItem *out, int max); // items for the table around the cursor; 0 outside of one
bool editor_menu_run(UI *ui, Editor *e, int id);          // runs one of those, true if it was one
