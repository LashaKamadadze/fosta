// The settings dialog: its frame, the search, the rows, and the simple pages.
#include "draw/image_box.h"
#include "app/prefs.h"
#include "app/shell.h"
#include "app/reader.h"
#include "app/compose.h"
#include "app/calendar.h"
#include "app/contacts.h"
#include "base/loop.h"
#include "pim/pim.h"
#include "sys/sys.h"
#include <errno.h>
#include <ftw.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

Prefs pf;

static struct {
    Buf search;
    float height[PAGE_COUNT + 1]; // of each page as last drawn; the last is the search
    bool in_page;                 // narrow: the page is showing, not the list of pages
    bool was_open, focus_search, opened, back; // back: the arrow beside the title was clicked
    bool sub;                     // a page inside the page is showing
    float above;                  // where the page around it was scrolled to
    int page;
    const char *goal;             // the setting that All commands was asked for: brought into view, and lit for a moment
    float goal_y;
    double lit;
} st;

static const struct { const char *name; Icon icon; const char *words; } pages[PAGE_COUNT] = {
    [PAGE_GENERAL] = {"General", IC_SETTINGS, "language time start"},
    [PAGE_LOOK] = {"Look", IC_PALETTE, "theme appearance"},
    [PAGE_ACCOUNTS] = {"Accounts", IC_PERSON, "identity signature"},
    [PAGE_WRITING] = {"Writing", IC_COMPOSE, "compose"},
    [PAGE_READING] = {"Reading", IC_READ, "letters"},
    [PAGE_NOTIFY] = {"Notifications", IC_BELL, "alerts"},
    [PAGE_RULES] = {"Rules", IC_RULES, "filters sieve"},
    [PAGE_LABELS] = {"Labels", IC_LABEL, "tags"},
    [PAGE_TEMPLATES] = {"Templates", IC_TEMPLATE, "snippets"},
    [PAGE_VACATION] = {"Automatic reply", IC_SUN, "away out of office holiday"},
    [PAGE_KEYS] = {"Shortcuts", IC_KEYBOARD, "keyboard keys"},
    [PAGE_PRIVACY] = {"Privacy", IC_SHIELD, "security lock"},
    [PAGE_ABOUT] = {"About", IC_INFO, "version data"},
};

// ── Rows ────────────────────────────────────────────────────────
int pref_field(Id id, Rect r, Buf *text, FieldOpt o) { // Esc leaves the field; the next one closes the dialog
    int f = ui_field(app.ui, id, r, text, o);
    if (f & FIELD_ESC) ui_focus(app.ui, 0);
    return f;
}
// Esc is taken before the editor sees it, which in a list would keep the first one for Tab. While a button is held it is
// the editor's: a picture that is being resized goes back to its size
bool pref_editor(Id id, Editor *e, Rect r, EditOpt o) {
    UI *ui = app.ui;
    static bool held;
    int n;
    const Event *ev = ui_events(ui, &n);
    for (int i = 0; i < n; i++) if (ev[i].type == EV_BUTTON && ev[i].button == BTN_LEFT) held = ev[i].down;
    if (!held && ui_has_focus(ui, id) && ui_key(ui, KEY_ESC, 0)) ui_focus(ui, 0);
    bool changed = false;
    editor_view(ui, id, e, r, o, &changed);
    return changed;
}
void pref_name(Id id, Rect r, const char *name, const char *hint) {
    ui_access(app.ui, id, r, "text", name, NULL);
    if (hint && *hint) ui_access_hint(app.ui, id, hint);
}
float pref_line(Type t) {
    TextStyle s = ui_type(app.ui, t);
    return roundf(s.size * (s.size >= 20 ? 1.25f : 1.45f));
}
// Large text in a narrow window: smaller rather than cut, or broken inside of a word
Type pref_fit(const char *s, float w, Type from, bool whole) {
    static const Type sizes[] = {T_HERO, T_TITLE, T_HEAD, T_BODY_BOLD, T_SMALL, T_TINY};
    int k = 0;
    while (k < COUNT(sizes) - 1 && sizes[k] != from) k++;
    for (int last = from == T_SMALL ? COUNT(sizes) - 1 : 3; k < last; k++) {
        float most = 0;
        for (const char *p = s; *p; p += strspn(p, " ")) {
            size_t n = whole ? strlen(p) : strcspn(p, " ");
            most = MAX(most, text_width_l(app.ui->d, ui_type(app.ui, sizes[k]), p, (int)n));
            p += n;
        }
        if (most <= w) break;
    }
    return sizes[k];
}
bool pref_searching(void) { return pf.needle != NULL; }

// Every word that was typed must be somewhere in the setting, in either language
static const char *shown(Whose of, const char *s) { return s && of == OURS ? tr(s) : s; }
bool pref_hit(Whose of, const char *label, const char *hint, const char *words) {
    if (!pf.needle) return true;
    Buf hay = {0};
    const char *parts[] = {label, shown(of, label), hint, shown(of, hint), words, pf.section, shown(pf.section_of, pf.section),
                           pages[pf.page].name, tr(pages[pf.page].name), pages[pf.page].words};
    for (int i = 0; i < COUNT(parts); i++) if (parts[i]) { buf_str(&hay, parts[i]); buf_ch(&hay, ' '); }
    bool all = true;
    for (const char *s = pf.needle; *s && all;) {
        while (*s == ' ') s++;
        const char *e = s;
        while (*e && *e != ' ') e++;
        if (e == s) break;
        char *word = arena_strndup(&app.ui->frame, s, (size_t)(e - s));
        all = str_ifind(hay.p, word) != NULL;
        s = e;
    }
    buf_free(&hay);
    return all;
}
float pref_para(float x, float w, Type t, Color c, const char *s) {
    UI *ui = app.ui;
    float h = dl_paragraph(ui->d, ui_type(ui, t), rect(x, pf.y, w, 4000), pref_line(t), 0, c, s, -1);
    pf.y += h;
    return h;
}
void pref_gap(float h) { if (!pf.needle) pf.y += h; }
void pref_note(const char *s) {
    if (pf.needle) return;
    pref_para(pf.x, MIN(pf.w, 560), T_BODY, app.ui->t->text2, tr(s));
    pf.y += 8;
}
static void page_title(void) { // above the hits of a page; leads to it
    UI *ui = app.ui;
    if (pf.page_shown || !pf.needle) return;
    pf.page_shown = true;
    if (pf.hits) pf.y += 20;
    float h = pref_line(T_HEAD);
    const char *name = tr(pages[pf.page].name);
    if (ui_link(ui, ID("hit-page-%d", pf.page), pf.x, pf.y + h * .75f, T_BODY_BOLD, name)) settings_open(pf.page);
    pf.y += h + 4;
    pf.first = true;
}
static void section_head(void) {
    UI *ui = app.ui;
    if (pf.section_shown || !pf.section || pf.needle) return;
    pf.section_shown = true;
    if (pf.y > pf.view.y + 1 && !(pf.first && pf.y < 0)) pf.y += 28;
    float h = dl_paragraph(ui->d, ui_type(ui, T_HEAD), rect(pf.x, pf.y, pf.w, 0), pref_line(T_HEAD), 2, ui->t->text, shown(pf.section_of, pf.section), -1);
    ui_access(ui, ID("section-%s", pf.section), rect(pf.x, pf.y, pf.w, h), "heading", shown(pf.section_of, pf.section), NULL);
    pf.y += h + 2;
    if (pf.section_hint) pref_para(pf.x, MIN(pf.w, 560), T_BODY, ui->t->text2, shown(pf.section_of, pf.section_hint));
    pf.y += 6;
    pf.first = true;
}
void pref_section_as(Whose of, const char *title, const char *hint) {
    pf.section = title;
    pf.section_of = of;
    pf.section_hint = hint;
    pf.section_shown = false;
    section_head();
}
Rect pref_block(float h) {
    Rect r = rect(pf.x, pf.y, pf.w, h);
    pf.y += h;
    return r;
}
bool pref_row_as(Whose of, const char *label, const char *hint, const char *words, float cw, Rect *control) {
    UI *ui = app.ui;
    if (!pref_hit(of, label, hint, words)) return false;
    page_title();
    pf.hits++;
    if (!pf.first) ui_separator(ui, rect(pf.x, pf.y, pf.w, 1));
    pf.first = false;
    TextStyle small = ui_type(ui, T_SMALL);
    float lh = pref_line(T_BODY), sl = pref_line(T_SMALL), ch = 32;
    const char *lt = shown(of, label), *ht = shown(of, hint);
    bool below = cw > 0 && (pf.w - cw < 200 || (ht && dl_paragraph(NULL, small, rect(0, 0, MIN(pf.w - cw - 24, 460), 4000), sl, 0, 0, ht, -1) > 4.5f * sl)); // a column of words beside a menu
    float lw = below ? pf.w : pf.w - cw - 24;
    float th = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, lw, 4000), lh, 0, 0, lt, -1);
    float hh = ht ? 2 + dl_paragraph(NULL, small, rect(0, 0, MIN(lw, 460), 4000), sl, 0, 0, ht, -1) : 0;
    float pad = pf.tight ? 4 : 10, inner = MAX(th + hh, below ? 0 : ch), h = inner + 2 * pad + (below ? ch + 8 : 0);
    if (st.goal && str_eq(st.goal, label) && !pf.needle) {
        st.goal_y = pf.y;
        float left = st.lit > 0 ? 1 - (float)((ui->now - st.lit) / 1.8) : 1;
        if (left > 0) dl_rect(ui->d, rect(pf.x - 12, pf.y, pf.w + 24, h), with_alpha(ui->t->accent, .16f * (ui->reduce_motion ? 1 : MIN(1, left * 2))), 8), ui_repaint(ui);
        else st.goal = NULL;
    }
    float y = pf.y + pad + (inner - th - hh) / 2;
    dl_paragraph(ui->d, ui_type(ui, T_BODY), rect(pf.x, y, lw, 4000), lh, 0, ui->t->text, lt, -1);
    if (ht) dl_paragraph(ui->d, small, rect(pf.x, y + th + 2, MIN(lw, 460), 4000), sl, 0, ui->t->text2, ht, -1);
    ui_access(ui, ID("row-%d-%s", pf.page, label), rect(pf.x, y, lw, th + hh), "label", lt, ht);
    if (control) *control = below ? rect(pf.x, pf.y + pad + inner + 8, MIN(cw, pf.w), ch) : rect(pf.x + pf.w - cw, pf.y + pad + (inner - ch) / 2, cw, ch);
    pf.y += h;
    return true;
}
bool pref_toggle_as(Whose of, const char *label, const char *hint, const char *words, bool *v) {
    UI *ui = app.ui;
    Rect c;
    if (!pref_row_as(of, label, hint, words, 40, &c)) return false;
    Id id = ID("toggle-%d-%s", pf.page, label);
    Rect t = rect(c.x + c.w - 36, c.y + 6, 36, 20);
    bool changed = ui_toggle(ui, id, t, v);
    ui_access(ui, id, t, "switch", shown(of, label), *v ? tr("On") : tr("Off"));
    if (hint) ui_access_hint(ui, id, shown(of, hint));
    if (changed) settings_changed();
    return changed;
}
float pref_date_width(void) { // the longest month and a year
    float w = 220;
    for (int i = 0; i < 12; i++) w = MAX(w, ui_button_width(app.ui, IC_CALENDAR, arena_printf(&app.ui->frame, "28 %s 2028", tr_month(i, false)), 0));
    return ceilf(w);
}
float pref_width(const char *const *items, int n) {
    TextStyle s = ui_type(app.ui, T_BODY);
    float w = 0;
    for (int i = 0; i < n; i++) w = MAX(w, text_width_l(app.ui->d, s, items[i], -1));
    return MIN(ceilf(w) + 48, 320);
}
bool pref_select_as(Whose of, const char *label, const char *hint, const char *words, const char *const *items, int n, int *v) {
    UI *ui = app.ui;
    Rect c;
    if (!pref_row_as(of, label, hint, words, pref_width(items, n), &c)) return false;
    Id id = ID("select-%d-%s", pf.page, label);
    bool chosen = ui_select(ui, id, c, items, n, v);
    ui_access(ui, id, c, "combobox", shown(of, label), *v >= 0 && *v < n ? items[*v] : "");
    if (hint) ui_access_hint(ui, id, shown(of, hint));
    if (!chosen) return false;
    settings_changed();
    return true;
}
bool pref_choice_as(Whose of, const char *label, const char *hint, const char *words, const char *const *items, int n, int *v) {
    UI *ui = app.ui;
    Rect c;
    float each = pref_width(items, n) - 48 + 28;
    if (each * (float)n > pf.w) return pref_select_as(of, label, hint, words, items, n, v);
    if (!pref_row_as(of, label, hint, words, each * (float)n, &c)) return false;
    Id id = ID("choice-%d-%s", pf.page, label);
    bool chosen = ui_segmented(ui, id, c, items, n, v);
    ui_access(ui, id, c, "tablist", shown(of, label), *v >= 0 && *v < n ? items[*v] : "");
    if (hint) ui_access_hint(ui, id, shown(of, hint));
    if (!chosen) return false;
    settings_changed();
    return true;
}
bool pref_button_as(Whose of, const char *label, const char *hint, const char *words, Icon icon, const char *button, int flags) {
    UI *ui = app.ui;
    Rect c;
    const char *b = tr(button);
    if (!pref_row_as(of, label, hint, words, ui_button_width(ui, icon, b, flags), &c)) return false;
    Id id = ID("button-%d-%s", pf.page, label);
    bool hit = ui_button(ui, id, c, icon, b, flags);
    ui_access_hint(ui, id, hint ? arena_printf(&ui->frame, "%s. %s", shown(of, label), shown(of, hint)) : shown(of, label)); // "Open" what?
    return hit;
}
int pref_text_as(Whose of, const char *label, const char *hint, const char *words, Buf *text, const char *placeholder, float w) {
    UI *ui = app.ui;
    Rect c;
    if (!pref_row_as(of, label, hint, words, w, &c)) return 0;
    Id id = ID("text-%d-%s", pf.page, label);
    int f = pref_field(id, c, text, (FieldOpt){.placeholder = placeholder ? tr(placeholder) : NULL, .type = T_BODY});
    const char *example = placeholder ? tr(placeholder) : "", *more = hint ? shown(of, hint) : "";
    pref_name(id, c, shown(of, label), arena_printf(&ui->frame, "%s%s%s", more, *more && *example ? " " : "", example));
    return f;
}
void pref_drop(float top, void (*fn)(char **paths, int n, void *user)) {
    UI *ui = app.ui;
    if (pf.y == top) return; // the row does not match the search
    Rect r = inset(rect(pf.x, top, pf.w, pf.y - top), -12, 0);
    if (ui_drag_over(ui, r, "text/uri-list")) ui_frame(ui, r, 6, 2);
    size_t n;
    const void *uris = ui_drop(ui, r, "text/uri-list", &n);
    if (!uris) return;
    char **paths;
    int k = uri_list_paths(uris, n, &paths);
    if (k) fn(paths, k, NULL);
    for (int i = 0; i < k; i++) free(paths[i]);
    free(paths);
}
// A page inside a page takes over the title of the dialog, with a way back
bool pref_back(const char *title) {
    UI *ui = app.ui;
    pf.sub = arena_strndup(&ui->frame, title, strlen(title));
    bool back = st.back;
    st.back = false;
    if (ui_key(ui, KEY_LEFT, MOD_ALT)) back = true;
    ui_capture_escape(ui);
    if (!ui_typing(ui) && ui_key(ui, KEY_ESC, 0)) back = true;
    if (back) ui_repaint(ui);
    return back;
}

// ── Colours ─────────────────────────────────────────────────────
const u32 pref_inks[8] = {0xFFC8385A, 0xFF2C5F93, 0xFF23806B, 0xFFB9791F, 0xFF7B4A8E, 0xFF50677F, 0xFFA94F35, 0xFF5E7A32};
static const char *const ink_names[8] = {"Carmine", "Prussian blue", "Viridian", "Ochre", "Plum", "Slate", "Brick", "Moss"};
bool pref_swatches(Id id, float x, float y, u32 *color) {
    UI *ui = app.ui;
    bool chosen = false;
    ui_push_id(ui, id);
    for (int i = 0; i < 8; i++) {
        Rect r = rect(x + (float)i * 32, y, 24, 24);
        Id one = ID("ink-%d", i);
        Hit h = ui_hit(ui, one, r);
        bool on = (*color | 0xFF000000) == pref_inks[i];
        dl_circle(ui->d, r.x + 12, r.y + 12, h.hover && !on ? 11 : 10, pref_inks[i]);
        if (on) dl_icon(ui->d, IC_CHECK, r.x + 5, r.y + 5, 14, 0xFFFFFFFF);
        if (ui_focus_visible(ui, one)) ui_focus_ring(ui, r, 12);
        ui_tooltip(ui, one, r, tr(ink_names[i]));
        ui_access(ui, one, r, "radio", tr(ink_names[i]), on ? "1" : "0");
        if (h.hover) ui_cursor(ui, CUR_POINTER);
        if (h.clicked && !on) *color = pref_inks[i], chosen = true;
    }
    ui_pop_id(ui);
    return chosen;
}
bool pref_swatch_button(Id id, Rect r, u32 *color) {
    UI *ui = app.ui;
    Hit h = ui_hit(ui, id, r);
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    if (h.hover) { dl_rect(ui->d, r, ui->t->hover, 6); ui_cursor(ui, CUR_POINTER); }
    dl_circle(ui->d, cx, cy, 7, *color | 0xFF000000);
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 6);
    ui_tooltip(ui, id, r, tr("Colour"));
    ui_access(ui, id, r, "button", tr("Colour"), NULL);
    ui_push_id(ui, id);
    Id pop = ID("inks");
    ui_pop_id(ui);
    if (h.clicked) ui_popup_open(ui, pop, r);
    Rect body;
    bool changed = false;
    if (ui_popup_begin(ui, pop, 8 * 32 + 16, 48, &body)) {
        changed = pref_swatches(pop, body.x + (body.w - 248) / 2, body.y + (body.h - 24) / 2, color);
        ui_popup_end(ui);
        if (changed) ui_popup_close(ui, pop);
    }
    return changed;
}

void pref_frame(Rect r, bool focused) { // as ui_field has it: on a light ground yellow alone is too faint, so a dark line carries it
    if (focused) ui_frame(app.ui, r, 6, 2);
    else dl_border(app.ui->d, r, app.ui->t->line, 6, 1);
}
// ── A small rich text field ─────────────────────────────────────
static struct { u64 e; bool shown; int asked; } picture; // the field that gets the picture, as long as it is showing: its editor_number, for it may be gone before the frame is over
typedef struct { int asked; Buf file; char *path; Image *im; } PictureJob; // path: it is still to be read there
static void picture_read(void *user) { // on a worker: a large one takes its time
    PictureJob *j = user;
    if (j->path) {
        Map m = map_file(j->path);
        if (m.p) buf_add(&j->file, m.p, m.n);
        unmap(m);
    }
    j->im = image_foreign(j->file.p, j->file.n, &(ImageAsk){.most_w = 1600}, NULL);
}
static void picture_ready(void *user) {
    PictureJob *j = user;
    Editor *e = editor_numbered(picture.e);
    if (j->asked == picture.asked && e && app.ui) { // the field may be another one by now
        if (j->im) editor_insert_image(e, NULL, j->im, MIN(j->im->w, 320));
        else ui_toast(app.ui, tr("This picture could not be read. Choose a JPEG, PNG or WebP file."), NULL, NULL, NULL);
        ui_repaint(app.ui);
    }
    image_free(j->im);
    buf_free(&j->file);
    free(j->path);
    free(j);
}
static void picture_put(const char *path, const void *p, size_t n) {
    PictureJob *j = xcalloc(1, sizeof *j);
    j->asked = ++picture.asked;
    if (path) j->path = xstrdup(path); else if (n) buf_add(&j->file, p, n);
    work_post(picture_read, picture_ready, j);
}
static void picture_picked(char **paths, int n, void *user) {
    if ((int)(intptr_t)user != picture.asked || !editor_numbered(picture.e) || !app.ui || !files_given(n)) return;
    picture_put(paths[0], NULL, 0); // it is read there: on a stick or in the network that may take long
}
static void picture_on(Rect r, Editor *e) {
    UI *ui = app.ui;
    if (ui_drag_over(ui, r, "text/uri-list") || ui_drag_over(ui, r, "image/*")) ui_frame(ui, r, 6, 2);
    size_t n;
    const void *data = ui_drop(ui, r, "text/uri-list", &n);
    if (data) {
        char **paths;
        int k = uri_list_paths(data, n, &paths);
        picture.e = editor_number(e), picture.shown = true; // from now on: this frame has passed the place where it is noted
        if (k) picture_picked(paths, 1, (void *)(intptr_t)++picture.asked);
        for (int i = 0; i < k; i++) free(paths[i]);
        free(paths);
    } else if ((data = ui_drop(ui, r, "image/*", &n))) picture.e = editor_number(e), picture.shown = true, picture_put(NULL, data, n);
}
static void picture_drop(Rect r, Editor *e) {
    ui_drop_for(app.ui, 4ull << 60 | editor_number(e));
    picture_on(r, e);
    ui_drop_for(app.ui, 0);
}
static void picture_forget(void) { // after a frame: its field went away, and the editor with it
    if (!picture.shown) picture.e = 0;
    picture.shown = false;
}
bool pref_rich(Id id, Editor *e, float min_h, const char *name, const char *placeholder) {
    UI *ui = app.ui;
    static const struct { Icon icon; u32 flag; const char *name; } marks[] = {
        {IC_BOLD, ST_BOLD, "Bold"}, {IC_ITALIC, ST_ITALIC, "Italic"}, {IC_UNDERLINE, ST_UNDERLINE, "Underline"}};
    static Buf url; // one popup at a time
    ui_push_id(ui, id);
    EditOpt opt = {.placeholder = placeholder ? tr(placeholder) : NULL, .type = T_BODY};
    float need = editor_height(ui, e, pf.w - 24, opt), h = MAX(min_h, need + 24);
    Rect box = pref_block(36 + h), bar = {box.x + 4, box.y + 4, box.w - 8, 28}, text = {box.x + 12, box.y + 36 + 10, box.w - 24, h - 20};
    bool focused = ui_has_focus(ui, ID("text"));
    dl_rect(ui->d, box, ui->t->hover, 6);
    pref_frame(box, focused);
    dl_rect(ui->d, rect(box.x + 1, box.y + 36, box.w - 2, 1), ui->t->line, 0);
    CharStyle cs = editor_style(e);
    float x = bar.x;
    for (int i = 0; i < COUNT(marks); i++, x += 30)
        if (ui_icon_button(ui, ID("mark-%d", i), rect(x, bar.y, 28, 28), marks[i].icon, tr(marks[i].name), BTN_QUIET | BTN_SMALL | (cs.flags & marks[i].flag ? BTN_ON : 0)))
            editor_toggle(e, marks[i].flag);
    x += 8;
    static const Color colors[] = {0, 0xFF50677F, 0xFFC8385A, 0xFF2C5F93, 0xFF23806B, 0xFFB9791F};
    Rect colour = rect(x, bar.y, 28, 28);
    if (ui_icon_button(ui, ID("colour"), colour, IC_TEXT_COLOR, tr("Text colour"), BTN_QUIET | BTN_SMALL)) ui_popup_open(ui, ID("colours"), colour);
    x += 30;
    Rect link = rect(x, bar.y, 28, 28), body;
    if (ui_icon_button(ui, ID("link"), link, IC_LINK, tr("Link"), BTN_QUIET | BTN_SMALL | (cs.flags & ST_LINK ? BTN_ON : 0))) {
        url.n = 0;
        buf_str(&url, cs.link ? cs.link : "https://");
        ui_popup_open(ui, ID("link-popup"), link);
        ui_focus(ui, ID("url"));
    }
    x += 30;
    if (ui_icon_button(ui, ID("picture"), rect(x, bar.y, 28, 28), IC_IMAGE, tr("Picture"), BTN_QUIET | BTN_SMALL)) {
        picture.e = editor_number(e);
        portal_open_files(false, picture_picked, (void *)(intptr_t)++picture.asked);
    }
    if (picture.e == editor_number(e)) picture.shown = true;
    x += 30;
    if (ui_icon_button(ui, ID("bullets"), rect(x, bar.y, 28, 28), IC_LIST_BULLET, tr("List"), BTN_QUIET | BTN_SMALL | (editor_para(e).kind == P_BULLET ? BTN_ON : 0)))
        editor_set_para(e, P_BULLET);
    if (ui_popup_begin(ui, ID("colours"), COUNT(colors) * 32 + 12, 48, &body)) {
        for (int i = 0; i < COUNT(colors); i++) {
            Rect r = rect(body.x + (body.w - COUNT(colors) * 32 + 8) / 2 + (float)i * 32, body.y + (body.h - 24) / 2, 24, 24);
            Hit hit = ui_hit(ui, ID("colour-%d", i), r);
            dl_circle(ui->d, r.x + 12, r.y + 12, hit.hover ? 11 : 10, colors[i] ? colors[i] : ui->t->text);
            if (hit.clicked) { editor_set_color(e, colors[i] ? colors[i] : ui->t->text, 0); ui_popup_close(ui, ID("colours")); }
        }
        ui_popup_end(ui);
    }
    if (ui_popup_begin(ui, ID("link-popup"), 340, 56, &body)) {
        const char *use = tr("Link");
        float bw = ui_button_width(ui, IC_NONE, use, BTN_PRIMARY);
        Rect in = rect(body.x + 12, body.y + (body.h - 32) / 2, body.w - 24, 32), go = cut_right(&in, bw);
        in.w -= 8;
        int f = pref_field(ID("url"), in, &url, (FieldOpt){.placeholder = "https://", .type = T_BODY});
        pref_name(ID("url"), in, tr("Link"), "https://");
        if (ui_button(ui, ID("use"), go, IC_NONE, use, BTN_PRIMARY) || f & FIELD_ENTER) {
            bool any = url.n && !str_eq(url.p, "https://");
            editor_set_link(e, any ? url.p : NULL);
            ui_popup_close(ui, ID("link-popup"));
        }
        ui_popup_end(ui);
    }
    ui_push_clip(ui, rect(box.x + 1, box.y + 37, box.w - 2, h - 2), 0);
    bool changed = pref_editor(ID("text"), e, text, opt);
    pref_name(ID("text"), text, tr(name), opt.placeholder);
    ui_pop_clip(ui);
    ui_pop_id(ui);
    picture_drop(box, e);
    return changed;
}

// ── A date ──────────────────────────────────────────────────────
bool pref_date(Id id, Rect r, const char *name, i64 *day) {
    UI *ui = app.ui;
    typedef struct { int y, m; } State;
    State *s = ui_state(ui, id, sizeof *s);
    char text[64];
    time_t t = (time_t)*day;
    struct tm tm;
    localtime_r(&t, &tm);
    snprintf(text, sizeof text, "%d %s %d", tm.tm_mday, tr_month(tm.tm_mon, false), tm.tm_year + 1900);
    ui_push_id(ui, id);
    Id pop = ID("month");
    if (ui_button(ui, id, r, IC_CALENDAR, text, BTN_LEFT_ALIGN)) { s->y = tm.tm_year; s->m = tm.tm_mon; ui_popup_open(ui, pop, r); }
    ui_access(ui, id, r, "button", tr(name), text);
    Rect b;
    bool changed = false;
    if (ui_popup_begin(ui, pop, 7 * 36 + 24, 32 + 24 + 6 * 32 + 28, &b)) {
        b = inset(b, 12, 12);
        ui_textf(ui, rect(b.x + 8, b.y, b.w - 80, 32), T_BODY_BOLD, ui->t->text, -1, "%s %d", tr_month(s->m, false), s->y + 1900);
        if (ui_icon_button(ui, ID("before"), rect(b.x + b.w - 64, b.y, 32, 32), IC_CHEVRON_LEFT, tr("Previous month"), BTN_QUIET)) s->m--;
        if (ui_icon_button(ui, ID("after"), rect(b.x + b.w - 32, b.y, 32, 32), IC_CHEVRON_RIGHT, tr("Next month"), BTN_QUIET)) s->m++;
        if (s->m < 0) s->m = 11, s->y--;
        if (s->m > 11) s->m = 0, s->y++;
        int week = cfg.week_monday ? 1 : 0;
        for (int i = 0; i < 7; i++)
            ui_text(ui, rect(b.x + (float)i * 36, b.y + 32, 36, 24), T_TINY, ui->t->text3, 0, tr_weekday(week + i, true));
        struct tm first = {.tm_year = s->y, .tm_mon = s->m, .tm_mday = 1, .tm_hour = 12, .tm_isdst = -1};
        mktime(&first);
        int lead = (first.tm_wday - week + 7) % 7;
        for (int i = 0; i < 42; i++) {
            struct tm d = {.tm_year = s->y, .tm_mon = s->m, .tm_mday = 1 + i - lead, .tm_isdst = -1};
            i64 v = mktime(&d);
            Rect c = rect(b.x + (float)(i % 7) * 36 + 2, b.y + 56 + (float)(i / 7) * 32, 32, 30);
            Id one = ID("day-%d", i);
            Hit h = ui_hit(ui, one, c);
            bool on = d.tm_mday == tm.tm_mday && d.tm_mon == tm.tm_mon && d.tm_year == tm.tm_year;
            if (on || h.hover) dl_rect(ui->d, c, on ? ui->t->accent : ui->t->hover, 6);
            if (ui_focus_visible(ui, one)) ui_focus_ring(ui, c, 6);
            ui_textf(ui, c, T_BODY, on ? ui->t->on_accent : d.tm_mon == s->m ? ui->t->text : ui->t->text3, 0, "%d", d.tm_mday);
            if (h.hover) ui_cursor(ui, CUR_POINTER);
            if (h.clicked) { *day = v; changed = true; ui_popup_close(ui, pop); }
        }
        ui_popup_end(ui);
    }
    ui_pop_id(ui);
    return changed;
}

// ── General ─────────────────────────────────────────────────────
static bool words_row(const char *label, const char *hint, const char *words, bool side, const char *const *en, int n, int *v) {
    const char *t[12];
    for (int i = 0; i < n; i++) t[i] = tr(en[i]);
    return (side ? pref_choice_as : pref_select_as)(OURS, label, hint, words, t, n, v);
}
static const Cmd row_cmds[] = {CMD_NONE, CMD_ARCHIVE, CMD_TRASH, CMD_SNOOZE, CMD_TOGGLE_READ, CMD_STAR, CMD_PIN, CMD_MOVE, CMD_LABEL, CMD_SPAM, CMD_MUTE};
static const char *const row_names[COUNT(row_cmds)] = {"Nothing", "Archive|verb", "Delete", "Snooze", "Read or unread", "Star", "Pin", "Move", "Label", "Spam", "Mute"};
static bool swipe_row(const char *label, int *v) {
    int at = 0;
    for (int i = 0; i < COUNT(row_cmds); i++) if ((int)row_cmds[i] == *v) at = i;
    if (!words_row(label, NULL, "gesture touchpad", false, row_names, COUNT(row_names), &at)) return false;
    *v = row_cmds[at];
    settings_changed();
    return true;
}
// The four buttons on the row under the pointer; list.c reads them
static void buttons_row(void) {
    enum { BUTTONS = 4 };
    static const char standard[] = "toggle-read snooze delete archive";
    UI *ui = app.ui;
    Rect c;
    const char *label = "Buttons on a letter in the list";
    if (!pref_row_as(OURS, label, "They show while the pointer rests on it.", "hover actions quick mouse", pf.w, &c)) return;
    const char *said = setting_get("list.buttons"), *names[COUNT(row_names)];
    int at[BUTTONS] = {0}, n = 0;
    for (const char *p = said ? said : standard; *p && n < BUTTONS; n++) {
        size_t k = strcspn(p, ", ");
        for (int i = 1; i < COUNT(row_cmds); i++) if (strlen(cmd_slug(row_cmds[i])) == k && !strncmp(p, cmd_slug(row_cmds[i]), k)) at[n] = i;
        if (k == 4 && !strncmp(p, "read", 4)) at[n] = 4; // as somebody may have written it by hand
        p += k;
        p += strspn(p, ", ");
    }
    for (int i = 0; i < COUNT(row_names); i++) names[i] = tr(row_names[i]);
    bool changed = false;
    // Beside each other where every choice can be read whole, else two and two, or one under the other (1051)
    float need = 0;
    for (int i = 0; i < COUNT(names); i++) need = MAX(need, ceilf(text_width_l(ui->d, ui_type(ui, T_BODY), names[i], -1)) + 38);
    int across = BUTTONS;
    while (across > 1 && (c.w - 8 * (float)(across - 1)) / (float)across < need) across /= 2;
    float w = (c.w - 8 * (float)(across - 1)) / (float)across;
    pf.y += (c.h + 8) * (float)(BUTTONS / across - 1);
    for (int i = 0; i < BUTTONS; i++) {
        Id id = ID("list-button-%d", i);
        Rect r = rect(c.x + (w + 8) * (float)(i % across), c.y + (c.h + 8) * (float)(i / across), w, c.h);
        changed |= ui_select(ui, id, r, names, COUNT(names), &at[i]);
        ui_access(ui, id, r, "combobox", arena_printf(&ui->frame, "%s, %d", tr(label), i + 1), names[at[i]]);
    }
    if (!changed) return;
    Buf b = {0};
    for (int i = 0; i < BUTTONS; i++) buf_fmt(&b, "%s%s", i ? " " : "", at[i] ? cmd_slug(row_cmds[at[i]]) : "nothing");
    setting_set("list.buttons", str_eq(b.p, standard) ? NULL : b.p);
    buf_free(&b);
    settings_changed();
}
static void page_general(void) {
    static const char *const langs[] = {"System language", "English", "ქართული"};
    int lang = !*cfg.language ? 0 : str_starts(cfg.language, "ka") ? 2 : 1;
    if (words_row("Language", NULL, "english georgian ქართული ენა", false, langs, 3, &lang)) {
        strcpy(cfg.language, lang == 2 ? "ka" : lang ? "en" : "");
        settings_changed();
    }
    char a[24], b[24];
    snprintf(a, sizeof a, "14:02");
    snprintf(b, sizeof b, "2:02 PM");
    const char *const clocks[] = {a, b};
    int clock = !cfg.clock24;
    if (pref_choice("Clock", NULL, "24 12 hours am pm time", clocks, 2, &clock)) { cfg.clock = clock + 1; settings_changed(); }
    const char *const days[] = {tr_weekday(1, false), tr_weekday(0, false)};
    int first = !cfg.week_monday;
    if (pref_choice("Weeks start on", NULL, "calendar monday sunday", days, 2, &first)) { cfg.week_start = first + 1; settings_changed(); }

    pref_section("Starting and closing", NULL);
    static int login = -1;
    static double asked;
    if (login < 0 || now_s() - asked > 10) login = autostart_get(), asked = now_s(); // may be changed outside
    bool on = login;
    if (pref_toggle("Start when you log in", NULL, "autostart boot", &on)) { login = on; autostart_set(on, cfg.start_hidden); }
    // Where nothing shows an icon the window is the only way back in, so Fosta ends with it (close_now), and this is what one has to know (1044)
    const bool none = cfg.tray && !app_run.headless && !tray_visible();
    pref_toggle("Keep running when the window is closed", none ? "Your desktop has no tray for the icon, so Fosta still ends with its window, and no new mail arrives until you open it again." : "New mail still arrives, and an icon stays in the tray.", "tray background quit", &cfg.tray);
    if (cfg.tray && pref_toggle("Start without a window", "Only the icon in the tray shows that Fosta is running.", "hidden minimised", &cfg.start_hidden) && login > 0)
        autostart_set(true, cfg.start_hidden);

    pref_section("Lists", NULL);
    static const char *const after[] = {"Open the next letter", "Open the previous letter", "Go back to the list"};
    words_row("After archiving or deleting", NULL, "advance", false, after, 3, &cfg.after_action);
    swipe_row("Swipe to the left", &cfg.swipe_left);
    swipe_row("Swipe to the right", &cfg.swipe_right);
    buttons_row();
}

// ── Look ────────────────────────────────────────────────────────
static void bar(Rect r, Color c) { dl_rect(app.ui->d, r, c, r.h / 2); }
// The window, very small, in the colours of a theme
static void tiny_window(Rect r, const Theme *t, bool dark) {
    DrawList *d = app.ui->d;
    static const char *const seeds[] = {"nino@example.org", "luka@example.org", "post@example.org"};
    dl_rect(d, r, t->ink, 0);
    Rect side = {r.x, r.y, r.w * .2f, r.h}, list = {side.x + side.w, r.y, r.w * .34f, r.h};
    Rect sheet = {list.x + list.w + 6, r.y + 8, r.w - side.w - list.w - 12, r.h - 4};
    bar(rect(side.x + 6, side.y + 10, side.w - 12, 6), t->accent);
    for (int i = 0; i < 4; i++) bar(rect(side.x + 6, side.y + 26 + (float)i * 9, (side.w - 12) * (i & 1 ? .6f : .85f), 3), with_alpha(t->text, .3f));
    dl_rect(d, list, t->desk, 0);
    for (int i = 0; i < 3; i++) {
        float y = list.y + 10 + (float)i * 26;
        dl_rect(d, rect(list.x + 6, y, 10, 12), stamp_ink(seeds[i], dark), 1);
        bar(rect(list.x + 21, y + 1, (list.w - 30) * .7f, 3.5f), with_alpha(t->text, i ? .45f : .9f));
        bar(rect(list.x + 21, y + 8, list.w - 30, 3), with_alpha(t->text, .25f));
    }
    dl_rect(d, sheet, t->sheet, 4);
    dl_rect(d, rect(sheet.x + sheet.w - 20, sheet.y + 7, 13, 16), stamp_ink(seeds[0], dark), 1);
    bar(rect(sheet.x + 8, sheet.y + 9, sheet.w * .5f, 5), with_alpha(t->text, .9f));
    for (int i = 0; i < 5; i++) bar(rect(sheet.x + 8, sheet.y + 32 + (float)i * 9, (sheet.w - 16) * (i == 4 ? .5f : i & 1 ? .92f : 1), 3), with_alpha(t->text, .35f));
}
static void theme_cards(void) {
    UI *ui = app.ui;
    static const char *const names[] = {"Same as the system", "Light", "Dark"};
    page_title();
    pf.hits++;
    float gap = 16, w = floorf(MIN(200, (pf.w - 2 * gap) / 3)), h = roundf(w * .6f);
    // Under a narrow picture a name takes two lines. Where one word alone is too long they are all smaller, and may reach into the gap
    float nw = w, word = 0;
    for (int i = 0; i < 3; i++)
        for (const char *p = tr(names[i]); *p; p += strcspn(p, " "), p += *p == ' ') word = MAX(word, text_width_l(ui->d, ui_type(ui, T_BODY_MED), p, (int)strcspn(p, " ")));
    bool tight = word > w;
    if (tight) nw = w + gap - 4;
    float lh = pref_line(tight ? T_SMALL : T_BODY), name_h = lh;
    for (int i = 0; i < 3; i++) name_h = MAX(name_h, dl_paragraph(NULL, ui_type(ui, tight ? T_SMALL : T_BODY_MED), rect(0, 0, nw, 0), lh, 2, 0, tr(names[i]), -1));
    Rect row = pref_block(h + 12 + name_h + 4);
    for (int i = 0; i < 3; i++) {
        Rect r = rect(row.x + (float)i * (w + gap), row.y, w, h);
        Id id = ID("theme-%d", i);
        Hit hit = ui_hit(ui, id, rect(r.x, r.y, w, row.h));
        bool on = cfg.theme == i;
        dl_push_clip(ui->d, r, 8);
        if (i) tiny_window(r, ui_theme(i == 2), i == 2);
        else {
            float half = roundf(w / 2);
            dl_push_clip(ui->d, rect(r.x, r.y, half, h), 0);
            tiny_window(r, ui_theme(false), false);
            dl_pop_clip(ui->d);
            dl_push_clip(ui->d, rect(r.x + half, r.y, w - half, h), 0);
            tiny_window(r, ui_theme(true), true);
            dl_pop_clip(ui->d);
        }
        dl_pop_clip(ui->d);
        dl_border(ui->d, r, on ? 0 : hit.hover ? ui->t->text3 : ui->t->line, 8, 1);
        if (on) ui_frame(ui, inset(r, -3, -3), 11, 2);
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, inset(r, -3, -3), 11);
        dl_paragraph(ui->d, ui_type(ui, tight ? T_SMALL : on ? T_BODY_MED : T_BODY), rect(r.x, r.y + h + 10, nw, 0), lh, 2, on ? ui->t->text : ui->t->text2, tr(names[i]), -1);
        ui_access(ui, id, r, "radio", tr(names[i]), on ? "1" : "0");
        if (hit.hover) ui_cursor(ui, CUR_POINTER);
        if (hit.clicked && (!on || app_run.look)) { cfg.theme = i; app_run.look = 0; app_theme_apply(); settings_changed(); }
    }
    pf.first = false;
}
// The accent: post yellow, or one of the inks that is neither red, which is for what cannot be undone, nor next to the
// colour of a warning. A swatch shows what one gets: the toolkit makes each lighter or darker until it can be read
static const struct { u32 color; const char *name; } accents[] = {
    {0, "Post yellow"}, {0xFF2C5F93, "Prussian blue"}, {0xFF23806B, "Viridian"}, {0xFF5E7A32, "Moss"}, {0xFF7B4A8E, "Plum"}, {0xFF50677F, "Slate"},
};
u32 accent_color(void) { return accents[CLAMP(cfg.accent, 0, COUNT(accents) - 1)].color; }
static void accent_row(void) {
    enum { N = COUNT(accents), STEP = 36 };
    UI *ui = app.ui;
    Rect c;
    if (!pref_row("Accent colour", NULL, "accent color yellow blue green purple grey highlight", N * STEP - 8, &c)) return;
    static Theme looks[2][N];
    Theme *look = looks[ui->t->dark];
    if (!look[0].accent) for (int i = 0; i < N; i++) look[i] = ui_theme_with(ui->t->dark, accents[i].color);
    Id group = ID("accent");
    ui_access(ui, group, c, "group", tr("Accent colour"), tr(accents[CLAMP(cfg.accent, 0, N - 1)].name));
    int to = cfg.accent;
    for (int i = 0; i < N; i++) {
        Rect r = rect(c.x + (float)i * STEP, c.y + 2, 28, 28);
        Id id = ID("accent-%d", i);
        Hit h = ui_hit(ui, id, r);
        bool on = cfg.accent == i;
        float cx = r.x + 14, cy = r.y + 14, size = h.hover && !on ? 12 : 11;
        dl_circle(ui->d, cx, cy, size, look[i].accent_line); // post yellow has an edge on a light ground, as its dots have
        if (look[i].accent_line != look[i].accent) dl_circle(ui->d, cx, cy, size - 1, look[i].accent);
        if (on) dl_icon(ui->d, IC_CHECK, cx - 8, cy - 8, 16, look[i].on_accent);
        if ((on || ui_has_focus(ui, id)) && ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 14); // one stop for Tab, the arrows do the rest
        ui_tooltip(ui, id, r, tr(accents[i].name));
        ui_access(ui, id, r, "radio", tr(accents[i].name), on ? "1" : "0");
        if (h.hover) ui_cursor(ui, CUR_POINTER);
        if (h.clicked) to = i;
        if (ui_has_focus(ui, id)) {
            if (ui_key(ui, KEY_RIGHT, 0) || ui_key(ui, KEY_DOWN, 0)) to = MIN(i + 1, N - 1);
            if (ui_key(ui, KEY_LEFT, 0) || ui_key(ui, KEY_UP, 0)) to = MAX(i - 1, 0);
            if (to != i) ui_focus(ui, ID("accent-%d", to));
        }
    }
    if (to == cfg.accent) return;
    cfg.accent = to;
    app_theme_apply();
    settings_changed();
}
// A few letters that obey the settings below them
static void sample(void) {
    UI *ui = app.ui;
    static const struct { const char *name, *mail, *subject, *text; bool unread; } mails[] = {
        {"Nino Beridze", "nino@example.org", "Photos from Svaneti", "The road was closed at Latali, so we walked the last part and it was the best of the whole trip.", true},
        {"Luka Maisuradze", "luka@example.org", "The keys", "They are with the neighbour on the second floor, she is home after six.", false},
    };
    static const float pads[] = {12, 9, 5};
    float lead = pref_line(T_BODY), small = pref_line(T_SMALL), pad = pads[CLAMP(cfg.density, 0, 2)];
    float stamp = cfg.show_stamps ? (cfg.density == 2 ? 24 : 32) : 0;
    float rh = MAX(pad * 2 + lead + small * (float)(1 + cfg.preview_lines), pad * 2 + stamp * 1.2f);
    float left = floorf(pf.w * .46f), h = MAX(rh * 2 + 16, 190);
    Rect box = pref_block(h), list = {box.x, box.y, left, h}, sheet = {box.x + left, box.y, box.w - left, h};
    dl_rect4(ui->d, list, ui->t->desk, (float[]){10, 0, 0, 10});
    dl_rect4(ui->d, sheet, ui->t->ink, (float[]){0, 10, 10, 0});
    dl_push_clip(ui->d, box, 10);
    for (int i = 0; i < 2; i++) {
        Rect r = rect(list.x + 14, list.y + 8 + (float)i * rh + pad, list.w - 28, rh - pad * 2);
        if (stamp > 0) {
            Addr a = {(char *)tr(mails[i].name), (char *)mails[i].mail};
            stamp_view(rect(r.x, r.y, stamp, roundf(stamp * 1.2f)), &a, mails[i].unread ? 0 : 1, 0);
            cut_left(&r, stamp + 12);
        }
        ui_text(ui, cut_top(&r, lead), mails[i].unread ? T_BODY_BOLD : T_BODY, ui->t->text, -1, tr(mails[i].name));
        ui_text(ui, cut_top(&r, small), T_SMALL, ui->t->text, -1, tr(mails[i].subject));
        if (cfg.preview_lines > 0) dl_paragraph(ui->d, ui_type(ui, T_SMALL), r, small, cfg.preview_lines, ui->t->text2, tr(mails[i].text), -1);
    }
    Rect paper = {sheet.x + 16, sheet.y + 16, sheet.w - 32, sheet.h};
    dl_rect(ui->d, paper, ui->t->sheet, 10);
    paper = inset(paper, 16, 14);
    float tl = pref_line(T_TITLE);
    ui_text(ui, cut_top(&paper, tl), T_TITLE, ui->t->text, -1, tr(mails[0].subject));
    cut_top(&paper, 10);
    TextStyle read = ui_type(ui, T_READ);
    read.family = (u8)(cfg.reading_font == 1 ? FAM_SERIF : cfg.reading_font == 2 ? FAM_MONO : FAM_UI);
    if (cfg.reading_font == 2) read.size *= .92f;
    dl_paragraph(ui->d, read, paper, roundf(read.size * 1.5f), 0, ui->t->text, tr(mails[0].text), -1);
    dl_pop_clip(ui->d);
}
static void page_look(void) {
    UI *ui = app.ui;
    // First on the page: all below moves when the text grows, and the button must stay under the pointer that presses it (449)
    Rect c;
    if (pref_row("Text size", NULL, "font zoom bigger smaller scale", 136, &c)) {
        static const float steps[] = {.85f, .92f, 1, 1.1f, 1.2f, 1.35f, 1.5f};
        int at = 0;
        for (int i = 1; i < COUNT(steps); i++) if (fabsf(steps[i] - cfg.text_scale) < fabsf(steps[at] - cfg.text_scale)) at = i;
        int to = at;
        if (ui_icon_button(ui, ID("smaller"), rect(c.x, c.y, 32, 32), IC_MINUS, tr("Smaller text"), at ? 0 : BTN_DISABLED)) to = at - 1;
        ui_textf(ui, rect(c.x + 32, c.y, 72, 32), T_BODY, ui->t->text, 0, "%d%%", (int)lroundf(cfg.text_scale * 100));
        if (ui_icon_button(ui, ID("larger"), rect(c.x + 104, c.y, 32, 32), IC_PLUS, tr("Larger text"), at < COUNT(steps) - 1 ? 0 : BTN_DISABLED)) to = at + 1;
        if (to != at) { cfg.text_scale = steps[CLAMP(to, 0, COUNT(steps) - 1)]; settings_changed(); }
    }
    pref_gap(12);
    if (!pf.needle || pref_hit(OURS, "Theme", NULL, "light dark system colours night day")) theme_cards();
    pref_gap(12);
    pf.first = true;
    accent_row();
    pref_gap(16);
    if (!pf.needle) sample();
    pref_gap(8);
    pf.first = true;
    static const char *const density[] = {"Roomy", "Normal", "Compact"};
    words_row("Spacing", NULL, "density compact", true, density, 3, &cfg.density);
    static const char *const fonts[] = {"Sans", "Serif", "Monospace"};
    words_row("Reading font", NULL, "reading font typeface", true, fonts, 3, &cfg.reading_font);
    const char *const lines[] = {tr("None"), "1", "2", "3"};
    pref_choice("Preview lines in the list", NULL, "preview snippet", lines, 4, &cfg.preview_lines);
    pref_toggle("Stamps", "Every sender has a stamp of their own, drawn from their address.", "avatar picture", &cfg.show_stamps);

    pref_section("Window", NULL);
    static const char *const layouts[] = {"List beside the letter", "List above the letter", "One at a time"};
    words_row("Layout", NULL, "columns panes split", false, layouts, 3, &cfg.layout);
    pref_toggle("Group the list by date", NULL, "today yesterday headings", &cfg.group_by_date);
    pref_toggle("Split the inbox", "People, notifications and newsletters each get their own tab.", "categories focused", &cfg.split_inbox);
    pref_toggle("Reduce motion", "The postmark no longer lands, and nothing slides or fades.", "animation accessibility", &cfg.reduce_motion);
}

// ── Writing ─────────────────────────────────────────────────────
static void lang_name(const char *code, char *out, int n) {
    static const struct { const char *code, *name; } known[] = {
        {"en", "English"}, {"ka", "ქართული"}, {"de", "Deutsch"}, {"fr", "Français"}, {"es", "Español"}, {"it", "Italiano"}, {"pt", "Português"}, {"nl", "Nederlands"},
        {"ru", "Русский"}, {"uk", "Українська"}, {"pl", "Polski"}, {"tr", "Türkçe"}, {"cs", "Čeština"}, {"sv", "Svenska"}, {"da", "Dansk"}, {"nb", "Norsk"}, {"hu", "Magyar"},
        {"ro", "Română"}, {"el", "Ελληνικά"}, {"hy", "Հայերեն"}, {"bg", "Български"}, {"hr", "Hrvatski"}, {"sk", "Slovenčina"}, {"sl", "Slovenščina"}, {"lt", "Lietuvių"}};
    const char *name = NULL;
    for (int i = 0; i < COUNT(known); i++) if (str_starts(code, known[i].code) && (code[2] == '_' || !code[2])) name = known[i].name;
    if (name && strlen(code) >= 5) snprintf(out, (size_t)n, "%s (%s)", name, code + 3);
    else snprintf(out, (size_t)n, "%s", name ? name : code);
}
static bool has_lang(const char *code) {
    size_t n = strlen(code);
    for (const char *p = cfg.spell_langs; (p = strstr(p, code)); p += n)
        if ((p == cfg.spell_langs || p[-1] == ',') && (!p[n] || p[n] == ',')) return true;
    return false;
}
static void set_lang(const char *code, bool on) {
    char out[sizeof cfg.spell_langs] = "", in[sizeof cfg.spell_langs];
    snprintf(in, sizeof in, "%s", cfg.spell_langs);
    for (char *save, *p = strtok_r(in, ", ", &save); p; p = strtok_r(NULL, ", ", &save))
        if (strcmp(p, code)) { if (*out) strcat(out, ","); strcat(out, p); }
    if (on && strlen(out) + strlen(code) + 2 < sizeof out) { if (*out) strcat(out, ","); strcat(out, code); }
    snprintf(cfg.spell_langs, sizeof cfg.spell_langs, "%s", out);
    spell_load(cfg.spell_langs);
    settings_changed();
}
static void page_writing(void) {
    UI *ui = app.ui;
    static const int seconds[] = {0, 5, 10, 20, 30, 60};
    const char *names[COUNT(seconds)];
    int at = 0;
    for (int i = 0; i < COUNT(seconds); i++) {
        names[i] = i ? arena_printf(&ui->frame, tr("%d seconds"), seconds[i]) : tr("Off");
        if (cfg.undo_send >= seconds[i]) at = i;
    }
    if (pref_select("Time to take back a letter", "The letter waits this long before it leaves.", "undo send delay", names, COUNT(seconds), &at)) {
        cfg.undo_send = seconds[at];
        settings_changed();
    }
    pref_toggle("Format as you type", "**Bold**, # for a heading and - for a list become formatting as you write.", "markdown", &cfg.markdown);
    pref_toggle("Remove the location and camera details from attached photos and videos", "Only what shows the picture is sent: not where or when it was taken, with which camera or by whom. You can put it all back in the letter. Where it cannot be removed, as from raw photos, that is said there. Other files and attached letters are not looked into.", "gps exif iptc place city privacy metadata picture film", &cfg.photo_place);
    pref_section("Spelling", NULL);
    pref_toggle("Check spelling", NULL, "dictionary", &cfg.spell);
    static char found[64][16];
    static int n = -1;
    if (n < 0) n = spell_available(found, COUNT(found));
    if (cfg.spell) for (int i = 0; i < n; i++) {
        char name[64];
        lang_name(found[i], name, sizeof name);
        bool on = has_lang(found[i]);
        if (pref_toggle_as(NAMED, arena_strndup(&ui->frame, name, strlen(name)), NULL, "spelling dictionary language", &on)) set_lang(found[i], on);
    }
    if (cfg.spell && !n) pref_note("No dictionaries were found. Install the hunspell dictionaries for your languages, then start Fosta again.");
    pref_section("Signatures and templates", NULL);
    if (pref_button("Signatures", "Each identity of an account has its own.", "identity footer", IC_NONE, "Open accounts", 0)) settings_open(PAGE_ACCOUNTS);
    if (pref_button("Templates", "Texts you write often, put in with a few characters.", "snippets", IC_NONE, "Open templates", 0)) settings_open(PAGE_TEMPLATES);
}

// ── Reading ─────────────────────────────────────────────────────
static void command_row(const char *label, const char *hint, const char *words, char *value, size_t size) {
    static struct { const char *label; Buf text; } typed[2];
    int i = !typed[0].label || typed[0].label == label ? 0 : 1;
    if (!typed[i].label) typed[i].label = label;
    UI *ui = app.ui;
    if (!ui_has_focus(ui, ID("text-%d-%s", pf.page, label)) && !str_eq(typed[i].text.p, value)) { typed[i].text.n = 0; buf_str(&typed[i].text, value); }
    if (pref_text_as(OURS, label, hint, words, &typed[i].text, "No command", 280) & FIELD_CHANGED) {
        snprintf(value, size, "%s", typed[i].text.p ? typed[i].text.p : "");
        settings_changed();
    }
}
static void page_reading(void) {
    pref_toggle("Group letters into conversations", NULL, "threads", &cfg.threads);
    if (cfg.threads) pref_toggle("Newest letter on top", NULL, "order conversation", &cfg.newest_first);
    static const int secs[] = {0, 1, 3, 10, -1};
    const char *names[COUNT(secs)];
    int at = 0;
    for (int i = 0; i < COUNT(secs); i++) {
        names[i] = secs[i] < 0 ? tr("Only by hand") : !secs[i] ? tr("As soon as it is open") : secs[i] == 1 ? tr("After 1 second") : arena_printf(&app.ui->frame, tr("After %d seconds"), secs[i]);
        if (cfg.mark_read == secs[i]) at = i;
    }
    if (pref_select("Mark a letter as read", NULL, "seen unread", names, COUNT(secs), &at)) { cfg.mark_read = secs[at]; settings_changed(); }
    pref_toggle("Darken letters in dark mode", "A letter made for a white page can still be shown in its own colours.", "night original colours", &cfg.dark_letters);
    pref_section("Your own tools", "Commands that get the text of a letter and print the answer. Letters leave this computer only if the command sends them away.");
    command_row("Translate with", NULL, "translation command", cfg.translate_cmd, sizeof cfg.translate_cmd);
    command_row("Summarise with", NULL, "summary command ai", cfg.summarize_cmd, sizeof cfg.summarize_cmd);
}

// ── Notifications ───────────────────────────────────────────────
static void clock_row(const char *label, int *minutes) {
    static char text[48][16];
    const char *items[48];
    for (int i = 0; i < 48; i++) { time_minutes(text[i], sizeof text[i], i * 30); items[i] = text[i]; }
    int at = CLAMP((*minutes + 15) / 30, 0, 47);
    if (pref_select_as(OURS, label, NULL, "quiet hours night do not disturb", items, 48, &at)) { *minutes = at * 30; settings_changed(); }
}
static void page_notify(void) {
    UI *ui = app.ui;
    pref_toggle("Notify about new mail", NULL, "alerts popup", &cfg.notify);
    static const char *const shows[] = {"Only “New mail”", "Sender and subject", "First words too"};
    words_row("What a notification shows", "Some desktops show notifications on the locked screen as well. The words of an encrypted letter are never shown.",
              "preview content private sender subject text", true, shows, 3, &cfg.notify_shows);
    pref_toggle("Play a sound", NULL, "ring audio", &cfg.notify_sound); // both also for reminders, which come in any case
    if (!cfg.notify && !pf.needle) return;
    pref_section("Quiet hours", NULL);
    bool quiet = cfg.quiet_from >= 0 && cfg.quiet_to >= 0;
    if (pref_toggle("Be quiet at night", "Mail still arrives, but nothing pops up for it. Reminders from the calendar still do.", "do not disturb quiet hours", &quiet)) {
        cfg.quiet_from = quiet ? 22 * 60 : -1;
        cfg.quiet_to = quiet ? 7 * 60 : -1;
        settings_changed();
    }
    if (quiet) { clock_row("Starts at", &cfg.quiet_from); clock_row("Ends at", &cfg.quiet_to); }
    for (int i = 0; i < account_count(); i++) {
        Account *a = account_at(i);
        ui_push_id(ui, ID("notify-%d", a->id));
        pref_section_as(NAMED, a->parent ? arena_printf(&ui->frame, tr("Shared by %s"), sharer_name(a)) : arena_strndup(&ui->frame, a->email, strlen(a->email)), NULL);
        bool on = !notify_silenced(a->id, 0);
        if (pref_toggle("This account", NULL, "account", &on)) notify_silence(a->id, 0, !on);
        if (on) for (int k = 0; k < box_count(); k++) {
            Mailbox *b = box_at(k);
            if (b->account != a->id || (b->role != ROLE_NONE && b->role != ROLE_INBOX)) continue;
            bool one = !notify_silenced(a->id, b->id);
            ui_push_id(ui, ID("box-%d", b->id));
            if (pref_toggle_as(NAMED, b->role == ROLE_INBOX ? tr("Inbox") : arena_strndup(&ui->frame, b->name, strlen(b->name)), NULL, "mailbox folder", &one)) notify_silence(a->id, b->id, !one);
            ui_pop_id(ui);
        }
        ui_pop_id(ui);
    }
}

// ── About ───────────────────────────────────────────────────────
static struct { int left, total, missing, before; double until; bool ok; char err[768], broke[256], dir[1024]; bool ask_wipe; } data; // missing: letters that are only on the server; before: so many were when it was looked last; until: how long more of them are waited for
static void export_look(void *user);
static void export_said(bool ok, int letters, const char *err);
// Where each of them goes. What lies in that folder is looked at beside the window (loop_aside): it may be a network folder that does not answer
typedef struct { char *name; const char *ending; int *ids, n, calendar; char file[1200]; } OutPlace; // ids: the letters, as they lay when it began: what is moved meanwhile belongs to it still. None of them and no calendar: the contacts
typedef struct { char dir[1024]; Vec(OutPlace) v; Vec(char *) names; bool demo; int why; } Places; // names: of the files of this export, as a file system sees them that does not tell large letters from small ones
static void place_find(Places *p, OutPlace *at) { // no two of them are the same file (735), and what lies there from an earlier export stays: it may have letters that are gone by now (844)
    char base[180], full[240];
    snprintf(base, sizeof base, "%s", at->name);
    if (strlen(at->name) >= sizeof base) base[utf8_prev(base, sizeof base - 1)] = 0; // no half character, and room for ".part"
    for (char *c = base; *c; c++) if (*c == '/' || (u8)*c < 32) *c = '-';
    p->why = EEXIST;
    for (int k = 1; k < 1000 && p->why == EEXIST; k++) {
        if (k == 1) snprintf(full, sizeof full, "%s.%s", base, at->ending); else snprintf(full, sizeof full, "%s %d.%s", base, k, at->ending);
        Buf small = {0};
        char ch[4];
        bool used = false;
        for (const char *s = full, *end = full + strlen(full); s < end;) buf_add(&small, ch, (size_t)utf8_put(ch, cp_lower(utf8_next(&s, end))));
        for (int i = 0; i < p->names.n && !used; i++) used = str_eq(p->names.v[i], small.p);
        struct stat sb;
        if (snprintf(at->file, sizeof at->file, "%s/%s", p->dir, full) >= (int)sizeof at->file) p->why = ENAMETOOLONG; // two that are cut off would be one
        else if (!used) p->why = !lstat(at->file, &sb) ? EEXIST : errno == ENOENT ? 0 : errno; // each by its name, for the folder may not be listed. Else nobody knows what lies there, and nothing is written
        if (!p->why) vec_push(&p->names, small.p); else buf_free(&small);
    }
}
static void places_find(void *user) { Places *p = user; for (int i = 0; i < p->v.n && !p->why; i++) place_find(p, &p->v.v[i]); }
static void export_box_name(const Mailbox *b, Buf *out, int deep) { // "Projects - Invoices"
    const Mailbox *up = b->parent && deep < 20 ? box_get(b->parent) : NULL;
    if (up) export_box_name(up, out, deep + 1), buf_str(out, " - ");
    buf_str(out, b->name);
}
static int export_missing(void) { int n = 0; for (int i = 0; i < box_count(); i++) n += mail_missing(box_at(i)->id); return n; }
static void beside_done(void *user, bool ok, const char *err) { // the contacts, or a calendar
    (void)user;
    if (!ok && !*data.broke) snprintf(data.broke, sizeof data.broke, "%s", err);
    else if (ok && *err) { const size_t n = strlen(data.err); snprintf(data.err + n, sizeof data.err - n, "%s%s", n ? " " : "", err); } // what is missing in it
}
static void book_done(bool ok, const char *err, void *user) { beside_done(user, ok, err); }
static void export_begin(void *user) { // each has its place now
    Places *p = user;
    char err[768] = "";
    bool ok = !p->why;
    int letters = 0;
    exports_gather(false);
    data.left = exports_bad();
    data.err[0] = data.broke[0] = 0;
    if (!ok) errno = p->why, file_unwritten(err);
    for (int i = 0; i < p->v.n && ok && p->demo == app.demo; i++) { // what has gone meanwhile is left out
        const OutPlace *at = &p->v.v[i];
        if (at->ids) letters += at->n, ok = mail_export(at->ids, at->n, at->file, true, err);
        else if (at->calendar && cal_get(at->calendar)) cal_export(at->calendar, at->file, beside_done, NULL);
        else if (at->calendar) { char gone[400]; snprintf(gone, sizeof gone, tr("“%.200s” is not there any more."), at->name); beside_done(NULL, true, gone); }
        else if (!contacts_export_then(at->file, book_done, NULL)) beside_done(NULL, false, tr("Another export is still going on."));
    }
    const bool over = p->demo != app.demo; // it was meant for the demo, or for what came after it
    for (int i = 0; i < p->v.n; i++) free(p->v.v[i].name), free(p->v.v[i].ids);
    for (int i = 0; i < p->names.n; i++) free(p->names.v[i]);
    vec_free(&p->v), vec_free(&p->names), free(p);
    if (over) return;
    data.total = letters;
    if (ok) { // the letters come from the server, one after the other. Also when nothing is on its way any more: what the last one has to say may still come (export_look)
        if (app.ui && (exports_busy() || loop_asides())) ui_toast(app.ui, tr("Exporting your letters. This can take a while."), NULL, NULL, NULL);
        loop_timer(.3, export_look, NULL);
        return;
    }
    export_said(ok, letters, err);
}
static void export_write(void) {
    Places *p = xcalloc(1, sizeof *p);
    p->demo = app.demo;
    snprintf(p->dir, sizeof p->dir, "%s", data.dir);
    for (int i = 0; i < account_count(); i++) for (int k = 0; k < box_count(); k++) {
        const Account *a = account_at(i);
        const Mailbox *b = box_at(k);
        if (b->account != a->id) continue;
        const List l = mail_list(&(Query){.box = b->id, .account = a->id});
        if (!l.n) continue;
        int *ids = xmalloc((size_t)l.n * sizeof *ids);
        memcpy(ids, l.v, (size_t)l.n * sizeof *ids);
        Buf name = {0};
        buf_fmt(&name, "%s ", a->email);
        export_box_name(b, &name, 0);
        vec_push(&p->v, ((OutPlace){.name = name.p, .ending = "mbox", .ids = ids, .n = l.n}));
    }
    if (contact_count()) vec_push(&p->v, ((OutPlace){.name = xstrdup("contacts"), .ending = "vcf"}));
    for (int i = 0; i < cal_count(); i++) {
        const Calendar *c = cal_at(i);
        const Account *a = account_get(c->account);
        Buf name = {0};
        if (a) buf_fmt(&name, "%s ", a->email);
        buf_str(&name, c->name);
        vec_push(&p->v, ((OutPlace){.name = name.p, .ending = "ics", .calendar = c->id}));
    }
    exports_gather(true); // it has begun: no second one, and who quits is asked
    saving_watch();
    loop_aside(places_find, export_begin, p);
}
// During the first sync, or in a very large mailbox, not every letter is here (746). They are fetched first, for as long as some still come
static void export_gather(void *user) {
    enum { PATIENCE = 30 };
    const double now = now_s();
    data.missing = export_missing();
    if (!user || data.missing < data.before) data.before = data.missing, data.until = now + PATIENCE;
    if (data.missing && now < data.until && mail_online()) {
        if (!user && app.ui) ui_toast(app.ui, tr("Fetching the letters that are not on this computer yet. Then they are exported."), NULL, NULL, NULL);
        exports_gather(true);
        mail_list_more(&(Query){.box = SMART_ALL_MAIL});
        loop_timer(.5, export_gather, &data);
        return;
    }
    exports_gather(false);
    if (exports_busy()) { exports_gather(true); loop_timer(.3, export_gather, &data); return; } // somebody has begun another one meanwhile
    export_write();
}
void export_to(const char *path, void *user) {
    (void)user;
    if (!path || exports_busy()) { if (path && app.ui) ui_toast(app.ui, tr("Another export is still going on."), NULL, NULL, NULL); return; }
    if (snprintf(data.dir, sizeof data.dir, "%s", path) >= (int)sizeof data.dir) { export_said(false, 0, ""); return; } // cut off it would be another folder
    export_gather(NULL);
}
static void export_look(void *user) {
    if (exports_busy() || loop_asides()) { loop_timer(.3, export_look, NULL); return; }
    if (!user) { loop_timer(.05, export_look, &data); return; } // what the last of them has to say comes a turn after it is through
    if (*data.broke) export_said(false, data.total, data.broke);
    else if (exports_bad() == data.left) export_said(true, data.total, ""); // else the account says what is missing
}
static void export_said(bool ok, int letters, const char *err) {
    char text[1000];
    if (ok && letters == 1) snprintf(text, sizeof text, "%s", tr("Exported 1 letter, your contacts and calendars"));
    else if (ok) snprintf(text, sizeof text, tr("Exported %d letters, your contacts and calendars"), letters);
    else snprintf(text, sizeof text, "%s", err[0] ? err : tr("The export stopped. Check that there is room in the folder and that you may write to it."));
    const size_t n = strlen(text);
    if (ok && data.missing == 1) snprintf(text + n, sizeof text - n, ". %s", tr("1 letter is missing: it is only on the server so far."));
    else if (ok && data.missing) snprintf(text + n, sizeof text - n, tr(". %d letters are missing: they are only on the server so far."), data.missing);
    const size_t k = strlen(text);
    if (ok && data.err[0]) snprintf(text + k, sizeof text - k, ". %s", data.err);
    if (app.ui) ui_toast(app.ui, text, NULL, NULL, NULL);
}
// ── Bringing over what another program has ──────────────────────
// A file of many letters gets a mailbox named like it, single letters go into the inbox. A new mailbox has to be on the
// server before letters can go into it, so its files wait for that
typedef struct { char **paths; int n, box; double until; } Bring;
static struct { int letters, box; bool counted; } brought; // of the last time, for the message
static bool many_letters(const char *path) { // an mbox, whatever its name: those of Thunderbird have no ending
    Map m = map_file(path); // which waits for nothing: a pipe with that name is no file
    if (!m.p) return false;
    bool yes = mbox_begins(m.p, m.n);
    unmap(m);
    return yes;
}
static bool one_letter(const char *path) { // "Received: from ...": files have all sorts of things in them
    Map m = map_file(path);
    if (!m.p) return false;
    const char *head = (const char *)m.p;
    size_t n = MIN(m.n, (size_t)128), k = 0;
    while (k < n && ((head[k] | 32) >= 'a' ? (head[k] | 32) <= 'z' : head[k] == '-')) k++;
    bool yes = k && k < n && head[k] == ':';
    unmap(m);
    return yes;
}
static Account *bring_to(void) { // the account one is looking at, or the first of one's own
    Mailbox *b = app.query.box > 0 ? box_get(app.query.box) : NULL;
    Account *a = b ? account_get(b->account) : NULL;
    return a && !a->parent ? a : pref_own_at(0);
}
static int box_like(Account *a, const char *path) {
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path, *dot = strrchr(base, '.');
    char name[128];
    snprintf(name, sizeof name, "%.*s", dot && dot > base ? (int)MIN(dot - base, 100) : 100, base);
    for (int i = 0; i < box_count(); i++) if (box_at(i)->account == a->id && str_ieq(box_at(i)->name, name)) return box_at(i)->id;
    return box_create(a->id, name, 0);
}
static void brought_show(void *user) { app.settings_open = app.setup_open = false; go_box((int)(intptr_t)user); }
static void brought_say(void) {
    if (!app.ui || !box_get(brought.box) || (brought.counted && !brought.letters)) return; // nothing new: mail_imports_over says so
    ui_toast(app.ui, letters_said(brought.counted ? brought.letters : -1, brought.box, app.demo), tr("Show"), brought_show, (void *)(intptr_t)brought.box);
}
static void brought_begin(void) { brought.letters = brought.box = 0, brought.counted = true; }
static bool bring_letters(const char *path, int box, char err[256]) {
    if (!mail_import(path, box, err)) return false;
    if (brought.box && brought.box != box) brought_say(), brought_begin(); // each mailbox its own number (845)
    const int n = mail_imported();
    if (n < 0) brought.counted = false; else brought.letters += n;
    brought.box = box;
    return true;
}
static bool unborn(const Mailbox *b) { return b && !app.demo && (!b->jid || !*b->jid || *b->jid == '#'); } // the server does not know it yet
static void bring_wait(void *user) {
    Bring *b = user;
    Mailbox *box = box_get(b->box);
    if (unborn(box) && now_s() < b->until) { loop_timer(.3, bring_wait, b); return; }
    char err[256] = "";
    brought_begin();
    if (box && !unborn(box) && bring_letters(b->paths[0], b->box, err)) brought_say();
    else shell_error(err[0] ? err : tr("The mailbox could not be made on the server, so nothing was imported. Try again when there is a connection."));
    free(b->paths[0]); free(b->paths); free(b);
}
static void bring_read(char **paths, int n, void *user) {
    const int account = (int)(intptr_t)user; // the one that was looked at when it was asked for
    char err[256] = "";
    int good = 0, fresh = 0, newer = 0, known = 0;
    bool people = false;
    contacts_brought(NULL, 0);
    brought_begin();
    Buf bad = {0};
    for (int i = 0, was = 0; i <= n; i++) {
        if (i && good == was) file_not_in(&bad, n, paths[i - 1], err[0] ? err : tr("This file could not be read."));
        if (i == n) break;
        was = good;
        *err = 0;
        const char *p = paths[i];
        if (str_ends(p, ".ics")) { if (cal_import(p, files_calendar(), err)) good++, cal_brought(&fresh, &newer, &known); continue; }
        if (contacts_file(p)) { if (contacts_bring(p, err)) good++, people = true; continue; }
        bool many = many_letters(p);
        if (!many && !str_ends(p, ".eml") && !str_ends(p, ".msg") && !one_letter(p) && !access(p, R_OK)) { snprintf(err, sizeof err, "%s", tr("There is no letter in this file.")); continue; }
        Account *a = account > 0 ? account_get(account) : NULL;
        if (account > 0 && !a) { snprintf(err, sizeof err, "%s", tr("This account is no longer here.")); continue; }
        if (!a) { snprintf(err, sizeof err, "%s", tr("Add an account first: the letters need a place on a server.")); continue; }
        Mailbox *inbox = box_role(a->id, ROLE_INBOX);
        int box = many ? box_like(a, p) : inbox ? inbox->id : 0;
        Mailbox *b = box_get(box);
        if (unborn(b)) {
            Bring *w = xmalloc(sizeof *w);
            *w = (Bring){xmalloc(sizeof(char *)), 1, box, now_s() + 30};
            w->paths[0] = xstrdup(p);
            loop_timer(.3, bring_wait, w);
            good++;
        } else good += bring_letters(p, box, err);
    }
    if (!app.ui) { buf_free(&bad); return; }
    // Each kind says for itself what came, and what was left out
    char said[400];
    contacts_brought(said, sizeof said);
    if (people) ui_toast(app.ui, said, NULL, NULL, NULL);
    if (fresh + newer + known) events_said(fresh, newer, known, said, sizeof said), ui_toast(app.ui, said, NULL, NULL, NULL);
    if (brought.box) brought_say();
    if (bad.n) shell_error(bad.p);
    buf_free(&bad);
}
void bring_over(char **paths, int n) { files_read(paths, n, bring_read, (void *)(intptr_t)(bring_to() ? bring_to()->id : 0)); }
static void import_files(char **paths, int n, void *user) { (void)user; if (files_given(n)) bring_over(paths, n); }
void bring_choose(void) { portal_open_files(true, import_files, NULL); }
void import_row(void) {
    float top = pf.y;
    if (pref_button("Import from another program", "From Thunderbird and others: letters as .mbox, .eml or .msg, contacts as .vcf, .csv or .ldif, calendars as .ics. An .mbox file gets a mailbox of its own.",
                    "thunderbird outlook gmail apple mail mbox eml vcard vcf csv ldif ics address book bring over move migrate old letters", IC_DOWNLOAD, "Choose files", 0)) bring_choose();
    pref_drop(top, import_files);
}

// ── Deleting everything ─────────────────────────────────────────
static char spared[2][1200]; // what is still needed, and the folders it lies in: see wipe_step
static int remove_one(const char *path, const struct stat *sb, int flag, struct FTW *f) {
    (void)sb, (void)flag, (void)f;
    if (!str_eq(path, spared[0]) && !str_eq(path, spared[1])) remove(path);
    return 0;
}
static void remove_all(void *path) { nftw(path, remove_one, 16, FTW_DEPTH | FTW_PHYS); } // links are removed, not followed
static void remove_tree(const char *path) { run_outside(remove_all, (void *)path); } // the folder too, and what it lies in is not ours
// The passwords of the accounts are deleted on threads, and a keyring takes its time. So the folder goes when that is done, and the keys last of all, which open what lay in
// it. Neither is waited for longer than PATIENCE: what is left then is said. The list of accounts knows of a password that is left, and the next start goes on with it
enum { PATIENCE = 30, READ_IT = 9 }; // seconds. The keyring may want its password first
typedef struct { int n; bool left; char (*certs)[65]; } Keys;
static struct { bool on, files, left; double until; Keys *keys; } wipe; // keys: a thread has them
static void wipe_step(void *user);
static void keys_done(void *user) {
    Keys *k = user;
    if (wipe.keys == k) wipe.keys = NULL, wipe.left |= k->left;
    free(k->certs), free(k);
}
static void *keys_run(void *user) {
    Keys *k = user;
    for (int i = -2; i < k->n; i++) {
        char name[80];
        if (i >= 0) snprintf(name, sizeof name, "smime-%s", k->certs[i]); else snprintf(name, sizeof name, "%s", i == -2 ? APP_ID : "cache");
        const char *kind = i == -2 ? "open-letters" : "key";
        secret_del(name, kind);
        k->left |= secret_where(name, kind) != SECRET_NOWHERE;
    }
    loop_post(keys_done, k);
    return NULL;
}
static void wipe_quit(void *user) { // no question comes now: that everything goes has been said (801)
    (void)user;
    wipe.on = false;
    compose_let_go(); // one that was begun while the keyring was waited for
    app_quit_sure(false);
}
static void list_gone(void) { // what says in which keyring to look has done its work
    *spared[0] = *spared[1] = 0;
    remove_tree(dir_data());
}
static void wipe_step(void *user) {
    (void)user;
    if (!wipe.on) return;
    const bool waits = now_s() < wipe.until && (wipe.files ? wipe.keys != NULL : mail_removing() > 0);
    if (waits) { loop_timer(.05, wipe_step, NULL); return; }
    if (!wipe.files) {
        Keys *k = xcalloc(1, sizeof *k);
        CertInfo *c = xcalloc(256, sizeof *c);
        const int n = app.demo ? 0 : CLAMP(smime_certs(c, 256), 0, 256);
        k->certs = xcalloc((size_t)MAX(n, 1), sizeof *k->certs);
        for (int i = 0; i < n; i++) if (c[i].secret) snprintf(k->certs[k->n++], sizeof *k->certs, "%.64s", c[i].fingerprint);
        free(c);
        wipe.files = true, wipe.left = mail_removed_left();
        *spared[0] = 0;
        if (wipe.left) snprintf(spared[0], sizeof spared[0], "%.1100s/accounts.json", dir_data());
        snprintf(spared[1], sizeof spared[1], "%.1100s/secrets/where", dir_data()); // in which keyring to look, also for the keys: without it one that is not running would count as having nothing (802)
        compose_let_go();
        settings_forget();
        mail_files_drop(); // else a file would be there again after its folder
        remove_tree(dir_cache());
        remove_tree(dir_data());
        remove_tree(dir_config());
        pthread_t t;
        // Not when a password is left: that keyring is closed or slow, and it would only ask once more
        const bool none = app.demo || wipe.left || pthread_create(&t, NULL, keys_run, k);
        if (none) { free(k->certs), free(k); wipe.left |= !app.demo; }
        else pthread_detach(t), wipe.keys = k, wipe.until = now_s() + PATIENCE;
        loop_timer(.05, wipe_step, NULL);
        return;
    }
    wipe.left |= wipe.keys != NULL;
    wipe.keys = NULL;
    if (!wipe.left) list_gone();
    if (!wipe.left || !app.ui) { wipe_quit(NULL); return; }
    ui_toast_for(app.ui, tr("Your accounts and files are gone, but your keyring did not delete everything. What is left there begins with “Fosta:”, and you can delete it yourself."), NULL, READ_IT, NULL, NULL);
    loop_timer(READ_IT, wipe_quit, NULL);
}
bool wipe_running(bool nobody) { // nobody: the session ends, and nobody waits for a keyring any more. The files go all the same, and the list says what is left
    if (wipe.on && nobody) {
        wipe.until = 0;
        if (!wipe.files) wipe_step(NULL);
        if (!wipe.left && !wipe.keys) list_gone();
        wipe.on = false;
    }
    return wipe.on;
}
static void wipe_everything(void) {
    if (wipe.on || app.demo) return; // the folders are the real ones (1043)
    wipe.on = true, wipe.files = wipe.left = false, wipe.until = now_s() + PATIENCE;
    if (autostart_get()) autostart_set(false, false); // a setting like the others, but it lies with the desktop's
    compose_let_go(); // else each of them would be kept once more, after its folder is gone, or ask whether it may go
    while (account_count()) account_remove(account_at(0)->id);
    sent_check(), closed_check();
    app.settings_open = false;
    wipe_step(NULL);
}
// The texts that belong to every copy, compiled in: they are there however Fosta was installed
static const char licence_text[] = {
#embed "../../LICENSE"
    , 0};
static const char notice_text[] = {
#embed "../../NOTICE"
    , 0};
static bool licences_open;
// Lines were broken for a terminal: put the paragraphs together again
static const char *reflow(const char *s) {
    Buf b = {0};
    int before = 0; // length of the line above
    for (const char *p = s; *p;) {
        const char *end = strchrnul(p, '\n'), *t = p;
        while (t < end && *t == ' ') t++;
        int n = (int)(end - t);
        bool begins = !n || *t == '*' || *t == '-' || (*t >= '0' && *t <= '9') || !strncmp(t, "Copyright", 9);
        if (n && strspn(t, "-") == (size_t)n) { before = 0; p = *end ? end + 1 : end; continue; } // a ruler
        if (b.n) buf_ch(&b, begins || before < 50 ? '\n' : ' ');
        buf_add(&b, t, (size_t)n);
        before = n;
        p = *end ? end + 1 : end;
    }
    while (b.n && b.p[b.n - 1] == '\n') b.p[--b.n] = 0;
    char *out = arena_strndup(&app.ui->frame, b.p ? b.p : "", b.n);
    buf_free(&b);
    return out;
}
static void licences_page(void) {
    if (pref_back(tr("Licence and notices"))) { licences_open = false; return; }
    pref_section("Fosta", NULL);
    pref_para(pf.x, pf.w, T_BODY, app.ui->t->text2, reflow(licence_text));
    pref_section("Data from others", NULL);
    pref_para(pf.x, pf.w, T_BODY, app.ui->t->text2, reflow(notice_text));
}
// How much of the mail stays on this computer
static void space_row(void) {
    static const int mb[] = {250, 1000, 5000, 20000};
    char size[COUNT(mb)][32];
    const char *items[COUNT(mb)];
    int now = cache_limit_mb(), at = 0;
    for (int i = 0; i < COUNT(mb); i++) {
        size_text(size[i], sizeof size[i], (u64)mb[i] * 1000000);
        items[i] = size[i];
        if (now >= mb[i]) at = i;
    }
    static u64 used;
    static double asked = -100;
    if (now_s() - asked > 5) { used = mail_cache_size(); asked = now_s(); }
    char have[32];
    size_text(have, sizeof have, used);
    const char *hint = arena_printf(&app.ui->frame, tr("Now about %s. When it is full, what you have not opened for the longest time goes first, and is fetched again when you need it."), have);
    if (pref_select("Space for letters and attachments", hint, "cache size limit disk storage", items, COUNT(mb), &at)) cache_limit_set(mb[at]);
}
static void page_about(void) {
    UI *ui = app.ui;
    if (licences_open && !pf.needle) { licences_page(); return; }
    if (!pf.needle) {
        Rect r = pref_block(104);
        dl_stamp(ui->d, rect(r.x, r.y, 72, 86), APP_ID, "ფ", 1, 1798704000, NULL, app_dark());
        ui_text(ui, rect(r.x + 96, r.y + 8, r.w - 96, 36), T_HERO, ui->t->text, -1, APP_NAME);
        ui_textf(ui, rect(r.x + 96, r.y + 46, r.w - 96, 20), T_BODY, ui->t->text2, -1, tr("Version %s"), app_version());
        pref_note("Fosta (ფოსტა) is Georgian for post. It is free software under the MIT licence, written in C, with no library but C’s own. A few tables of data come from Unicode, CLDR, libwebp and Adobe.");
        const char *l = tr("Licence and notices");
        if (ui_button(ui, ID("licences"), rect(pf.x, pf.y, ui_button_width(ui, IC_FILE_TEXT, l, 0), 32), IC_FILE_TEXT, l, 0)) licences_open = true;
        pf.y += 32;
    }
    pref_section("Your data", app.demo ? "The demo has folders of its own. They go when it ends, and with them all that you changed in it." : "Everything is kept in these folders on your computer. The copy of your mail is encrypted.");
    const struct { const char *label, *hint, *path; } dirs[] = {
        {"Settings", "Text files that you can read, edit and copy to another computer.", dir_config()},
        {"Data", "Keys, drafts and what waits to be sent.", dir_data()},
        {"Copy of your mail", "Can be deleted at any time; it is fetched again.", dir_cache()}};
    for (int i = 0; i < 3; i++) if (pref_button_as(OURS, dirs[i].label, dirs[i].hint, "folder files location path", IC_FOLDER, "Open folder", 0)) open_path(dirs[i].path);
    if (!app.demo) space_row();
    if (pref_button("Export everything", "Mail, contacts and calendars, in formats that other programs read.", "backup mbox takeout", IC_UPLOAD, "Choose a folder", 0)) portal_choose_folder(export_to, NULL);
    // Not in the demo: the accounts one sees there are made up, and these folders are the real ones (1043)
    if (!app.demo && pref_button("Delete everything", "Removes your accounts, settings, keys and the copy of your mail from this computer. Mail on the server stays.", "reset wipe erase uninstall", IC_TRASH, "Delete", BTN_DANGER)) data.ask_wipe = true;
}

// ── The frame ───────────────────────────────────────────────────
void prefs_leave(void) {
    accounts_leave();
    rules_leave();
    lists_leave();
    keys_leave();
    privacy_leave();
    licences_open = false;
}
bool prefs_unfinished(void) { return rules_unfinished() || identity_unfinished(); }
void prefs_unfinished_show(void) { identity_unfinished_show(); }
void settings_open(int page) {
    prefs_leave();
    app.settings_open = true;
    app.settings_page = st.page = CLAMP(page, 0, PAGE_COUNT - 1); // left already: what the caller opens on it stays open
    st.search.n = 0;
    if (st.search.p) st.search.p[0] = 0;
    st.in_page = true;
    st.above = 0;
    st.goal = NULL;
    if (app.ui) {
        *ui_scroll_offset(app.ui, ui_id(app.ui, "prefs-scroll-%d", app.settings_page)) = 0;
        ui_repaint(app.ui);
    }
}
void settings_open_at(int page, const char *label) {
    settings_open(page);
    st.goal = label, st.goal_y = -1, st.lit = 0;
}
static void run_page(int page) {
    static void (*const fns[PAGE_COUNT])(void) = {
        [PAGE_GENERAL] = page_general, [PAGE_LOOK] = page_look, [PAGE_ACCOUNTS] = page_accounts, [PAGE_WRITING] = page_writing, [PAGE_READING] = page_reading,
        [PAGE_NOTIFY] = page_notify, [PAGE_RULES] = page_rules, [PAGE_LABELS] = page_labels, [PAGE_TEMPLATES] = page_templates, [PAGE_VACATION] = page_vacation,
        [PAGE_KEYS] = page_keys, [PAGE_PRIVACY] = page_privacy, [PAGE_ABOUT] = page_about};
    pf.page = page;
    pf.section = pf.section_hint = NULL;
    pf.section_shown = pf.page_shown = false;
    pf.first = true;
    pf.tight = page == PAGE_KEYS;
    ui_push_id(app.ui, ui_id(app.ui, "prefs-page-%d", page));
    fns[page]();
    ui_pop_id(app.ui);
}
static void nav(Rect r, bool narrow) {
    UI *ui = app.ui;
    Rect top = cut_top(&r, 54);
    int f = pref_field(ID("prefs-search"), rect(top.x + 12, top.y + 14, top.w - 24 - (narrow ? 40 : 0), 32), &st.search,
                     (FieldOpt){.placeholder = tr("Search settings"), .icon = IC_SEARCH, .clearable = true, .type = T_BODY});
    if (f & FIELD_ESC) {
        if (st.search.n) { st.search.n = 0; st.search.p[0] = 0; ui_focus(ui, ID("prefs-search")); }
        else app.settings_open = false;
    }
    if (st.focus_search) { ui_focus(ui, ID("prefs-search")); st.focus_search = false; }
    if (st.opened) { ui_focus(ui, ID("nav-%d", app.settings_page)); st.opened = false; } // Tab and the arrows go on from here
    float ih = MAX(32, pref_line(T_BODY) + 12), content = (float)PAGE_COUNT * ih + 3 * 12 + 6 + 16;
    Scroll s = ui_scroll_begin(ui, ID("prefs-nav"), r, content);
    float y = r.y + 6 - *s.offset; // room for the ring around the first one
    for (int i = 0; i < PAGE_COUNT; i++) {
        if (i == PAGE_ACCOUNTS || i == PAGE_RULES || i == PAGE_KEYS) y += 12;
        Rect it = rect(r.x + 8, y, r.w - 16, ih);
        Id id = ID("nav-%d", i);
        Hit h = ui_hit(ui, id, it);
        bool on = !st.search.n && !narrow && app.settings_page == i;
        if (on || h.hover) dl_rect(ui->d, it, on ? ui->t->select : ui->t->hover, 6);
        if ((i == app.settings_page || ui_has_focus(ui, id)) && ui_focus_visible(ui, id)) ui_focus_ring(ui, it, 6); // one stop for Tab, the arrows do the rest
        dl_icon(ui->d, pages[i].icon, it.x + 8, it.y + (ih - 18) / 2, 18, on ? ui->t->text : ui->t->text2);
        ui_text(ui, rect(it.x + 36, it.y, it.w - 40, ih), on ? T_BODY_MED : T_BODY, on ? ui->t->text : ui->t->text2, -1, tr(pages[i].name));
        ui_access(ui, id, it, "tab", tr(pages[i].name), on ? "1" : "0");
        if (h.hover) ui_cursor(ui, CUR_POINTER);
        if (h.clicked) settings_open(i);
        if (ui_has_focus(ui, id)) {
            int to = ui_key(ui, KEY_DOWN, 0) ? i + 1 : ui_key(ui, KEY_UP, 0) ? i - 1 : i;
            if (to != i && to >= 0 && to < PAGE_COUNT) { settings_open(to); ui_focus(ui, ID("nav-%d", to)); }
        }
        y += ih;
    }
    ui_scroll_end(ui, &s);
}
static void close_button(Rect body) {
    UI *ui = app.ui;
    if (ui_icon_button(ui, ID("prefs-close"), rect(body.x + body.w - 44, body.y + 14, 32, 32), IC_CLOSE, arena_printf(&ui->frame, "%s|Esc", tr("Close")), BTN_QUIET)) app.settings_open = false;
}
void view_settings(void) {
    UI *ui = app.ui;
    if (app.settings_open && !st.was_open) st.focus_search = false, st.opened = true, st.page = app.settings_page;
    if (!app.settings_open && st.was_open) { prefs_leave(); settings_save(); }
    if (!app.settings_open) picture.e = 0;
    st.was_open = app.settings_open;
    float w = MIN(960, ui->w - 32), h = MIN(720, ui->h - 32);
    Rect body;
    if (!ui_modal_begin(ui, ID("settings"), &app.settings_open, w, h, &body)) return;
    ui_access(ui, ID("settings"), body, "dialog", tr("Settings"), NULL);
    app.settings_page = CLAMP(app.settings_page, 0, PAGE_COUNT - 1);
    if (st.page != app.settings_page) { prefs_leave(); st.page = app.settings_page; }
    bool narrow = w < 700, searching = st.search.n > 0;
    if (ui_key(ui, 'f', MOD_CTRL)) { st.in_page = false; st.focus_search = true; }
    const float side_w = MAX(220, roundf(200 * ui->text_scale) + 20);
    Rect r = body;
    if (!narrow || !st.in_page) {
        Rect side = narrow ? r : cut_left(&r, side_w);
        if (!narrow) dl_rect4(ui->d, side, ui->t->ink, (float[]){14, 0, 0, 14});
        else { dl_rect(ui->d, side, ui->t->sheet, 14); if (searching) cut_bottom(&side, side.h - 54); }
        nav(side, narrow);
        if (narrow && !searching) { close_button(body); ui_modal_end(ui); return; }
        if (narrow) cut_top(&r, 54);
    }
    // The page
    Rect head = cut_top(&r, narrow && searching ? 0 : 64);
    float pad = narrow ? 20 : 36;
    close_button(body);
    int slot = searching ? PAGE_COUNT : app.settings_page;
    Scroll s = ui_scroll_begin(ui, ID("prefs-scroll-%d", slot), r, st.height[slot]);
    float top = r.y - *s.offset;
    // The list on the left grows with the text, the right edge stays: there are the buttons, the ones for the text size too
    pf = (Prefs){.x = r.x + pad, .w = MIN(r.w - 2 * pad, narrow ? 640 : 860 - side_w), .y = top + 4, .view = rect(r.x, top + 4, r.w, r.h), .needle = searching ? st.search.p : NULL};
    if (searching) {
        for (int i = 0; i < PAGE_COUNT; i++) run_page(i);
        if (!pf.hits) ui_empty(ui, rect(r.x, r.y, r.w, r.h - 60), IC_SEARCH, tr("No setting like this"), tr("Try another word, or look through the pages on the left."));
    } else run_page(app.settings_page);
    picture_forget();
    if (!!pf.sub != st.sub) { // a page inside this one begins at its top; the way back leads to where one was
        st.sub = pf.sub;
        if (st.sub) st.above = *s.offset;
        *s.offset = st.sub ? 0 : st.above;
        ui_repaint(ui);
    }
    if (st.goal && !st.lit && st.goal_y >= 0) { // the page has been laid out once: now it can go there
        *s.offset = CLAMP(st.goal_y - top - r.h * .3f, 0, MAX(0, pf.y - top + 32 - r.h));
        st.lit = ui->now;
        ui_repaint(ui);
    }
    float height = pf.y - top + 32;
    if (fabsf(height - st.height[slot]) > .5f) { st.height[slot] = height; ui_repaint(ui); }
    ui_scroll_end(ui, &s);
    if (head.h > 0) {
        float lead = 0;
        if (narrow || pf.sub) {
            if (ui_icon_button(ui, ID("prefs-back"), rect(head.x + pad - 8, head.y + 18, 32, 32), IC_ARROW_LEFT, tr("Back"), BTN_QUIET)) {
                if (pf.sub) st.back = true;
                else st.in_page = false;
                ui_repaint(ui);
            }
            lead = 32;
        }
        const char *title = pf.sub ? pf.sub : searching ? tr("Found in settings") : tr(pages[app.settings_page].name);
        float tw = head.w - pad - lead - 56; // large text in a narrow window: a smaller title rather than a cut one
        ui_text(ui, rect(head.x + pad + lead, head.y + 16, tw, 36), pref_fit(title, tw, T_TITLE, true), ui->t->text, -1, title);
        ui_access(ui, ID("prefs-title"), rect(head.x + pad + lead, head.y + 16, head.w - pad - lead - 56, 36), "heading", title, NULL);
        if (*s.offset > 2) ui_separator(ui, rect(head.x, head.y + head.h - 1, head.w, 1)); // something is above
    }
    ui_modal_end(ui);
    const char *gone = tr("Your accounts, settings, keys and drafts that were not sent are gone for good. Mail on the server stays where it is.");
    const char *lost = data.ask_wipe ? account_lost(0) : ""; // what is only here (446)
    if (*lost) gone = arena_printf(&ui->frame, "%s %s", lost, gone);
    int answer = ui_confirm(ui, ID("wipe"), &data.ask_wipe, tr("Delete everything on this computer?"), gone, tr("Delete everything"), true);
    if (answer == 1) wipe_everything();
}
