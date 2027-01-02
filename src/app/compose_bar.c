// Formatting: the quiet bar over the foot of the letter, links and tables.
#include "app/compose.h"
#include <math.h>

Editor *active_editor(Composer *c) {
    if (c->last && (c->last == c->ed || c->last == c->sig || (c->last == c->quote && c->quote_open))) return c->last;
    return c->ed;
}
static void back_to_text(Composer *c, UI *ui) {
    Editor *e = active_editor(c);
    ui_focus(ui, comp_id(c, e == c->sig ? "signature" : e == c->quote ? "quote" : "letter"));
    compose_touch(c);
}

// The inks of the stamps are the colours to write in
typedef struct { const char *name; Color c; } Ink;
static const Ink inks[] = {
    {"Default", 0}, {"Carmine", 0xFFC8385A}, {"Prussian blue", 0xFF2C5F93}, {"Viridian", 0xFF23806B}, {"Ochre", 0xFFB9791F},
    {"Plum", 0xFF7B4A8E}, {"Slate", 0xFF50677F}, {"Brick", 0xFFA94F35}, {"Moss", 0xFF5E7A32},
};
static const Ink marks[] = {
    {"No highlight", 0}, {"Yellow", 0xFFFFE48A}, {"Rose", 0xFFF6CBD5}, {"Sky", 0xFFC9DDF2}, {"Mint", 0xFFC5E6DB},
    {"Sand", 0xFFF0DDB8}, {"Lilac", 0xFFE2D0EA}, {"Fog", 0xFFDDE4EA}, {"Leaf", 0xFFDBE6C4},
};

enum { FM_PARA = 1, FM_BOLD, FM_ITALIC, FM_UNDER, FM_STRIKE, FM_COLOR, FM_BULLET, FM_NUMBER, FM_QUOTE, FM_CODE, FM_ALIGN, FM_TABLE, FM_RULE, FM_CLEAR,
       FM_TEXT = 30, FM_H1, FM_H2, FM_H3, FM_LEFT, FM_CENTER, FM_RIGHT, FM_SMALL, FM_NORMAL, FM_LARGE, FM_HUGE, FM_IN, FM_OUT };
typedef struct { int id; Icon icon; const char *tip; int rank; bool gap; } Tool; // rank: the highest go into the menu first when it is narrow
static const Tool tools[] = {
    {FM_BOLD, IC_BOLD, "Bold|ctrl+b", 0, false}, {FM_ITALIC, IC_ITALIC, "Italic|ctrl+i", 1, false}, {FM_UNDER, IC_UNDERLINE, "Underline|ctrl+u", 2, false},
    {FM_STRIKE, IC_STRIKE, "Strikethrough|ctrl+shift+x", 9, false}, {FM_COLOR, IC_TEXT_COLOR, "Colour", 5, false},
    {FM_BULLET, IC_LIST_BULLET, "Bulleted list|ctrl+shift+8", 3, true}, {FM_NUMBER, IC_LIST_NUMBER, "Numbered list|ctrl+shift+7", 4, false},
    {FM_QUOTE, IC_QUOTE, "Quote|ctrl+shift+9", 7, false}, {FM_CODE, IC_CODE, "Code|ctrl+e", 11, false}, {FM_ALIGN, IC_ALIGN_LEFT, "Alignment", 10, false},
    {FM_TABLE, IC_TABLE, "Table", 12, true}, {FM_RULE, IC_NONE, "Dividing line", 13, false}, {FM_CLEAR, IC_NONE, "Clear formatting|ctrl+\\", 6, false},
};

static void apply(Composer *c, UI *ui, int id) {
    Editor *e = active_editor(c);
    switch (id) {
    case FM_BOLD: editor_toggle(e, ST_BOLD); break;
    case FM_ITALIC: editor_toggle(e, ST_ITALIC); break;
    case FM_UNDER: editor_toggle(e, ST_UNDERLINE); break;
    case FM_STRIKE: editor_toggle(e, ST_STRIKE); break;
    case FM_BULLET: editor_set_para(e, P_BULLET); break;
    case FM_NUMBER: editor_set_para(e, P_NUMBER); break;
    case FM_QUOTE: editor_set_para(e, P_QUOTE); break;
    case FM_CODE: { // some words, or whole lines
        Buf b = {0};
        editor_selected_text(e, &b);
        if (editor_para(e).kind == P_CODE || !b.n || memchr(b.p, '\n', b.n)) editor_set_para(e, P_CODE);
        else editor_toggle(e, ST_CODE);
        buf_free(&b);
        break;
    }
    case FM_RULE: editor_insert_rule(e); break;
    case FM_CLEAR: editor_clear_format(e); break;
    case FM_TEXT: editor_set_para(e, P_BODY); break;
    case FM_H1: case FM_H2: case FM_H3: if (editor_para(e).kind != (ParaKind)(P_H1 + id - FM_H1)) editor_set_para(e, (ParaKind)(P_H1 + id - FM_H1)); break;
    case FM_LEFT: case FM_CENTER: case FM_RIGHT: editor_align(e, id - FM_CENTER); break;
    case FM_SMALL: editor_set_size(e, 12); break;
    case FM_NORMAL: editor_set_size(e, 0); break;
    case FM_LARGE: editor_set_size(e, 18); break;
    case FM_HUGE: editor_set_size(e, 26); break;
    case FM_IN: editor_indent(e, 1); break;
    case FM_OUT: editor_indent(e, -1); break;
    default: return;
    }
    back_to_text(c, ui);
}

static void color_popup(Composer *c, UI *ui) {
    Id pop = comp_id(c, "colors");
    Rect b;
    if (!ui_popup_is_open(ui, pop) || !ui_popup_begin(ui, pop, 24 + 9 * 28, 138, &b)) return;
    Editor *e = active_editor(c);
    CharStyle now = editor_style(e);
    for (int k = 0; k < 2; k++) {
        float y = b.y + 10 + (float)k * 62;
        ui_text(ui, (Rect){b.x + 14, y, b.w - 28, 20}, T_SMALL, ui->t->text2, -1, k ? tr("Highlight") : tr("Text"));
        const Ink *list = k ? marks : inks;
        for (int i = 0; i < 9; i++) {
            Rect r = {b.x + 12 + (float)i * 28, y + 24, 28, 28};
            Id id = ui_id(ui, "ink-%d-%d", k, i);
            Hit h = ui_hit(ui, id, r);
            Color have = k ? now.back : now.color;
            bool on = (have & 0xFFFFFF) == (list[i].c & 0xFFFFFF) && (have != 0) == (list[i].c != 0);
            if (h.hover) dl_rect(ui->d, inset(r, 1, 1), ui->t->hover, 6);
            if (list[i].c) dl_rect(ui->d, inset(r, 5, 5), list[i].c, 4);
            else { // the way back
                dl_border(ui->d, inset(r, 5, 5), ui->t->text3, 4, 1);
                dl_line(ui->d, r.x + 8, r.y + 20, r.x + 20, r.y + 8, 1.25f, ui->t->text3);
            }
            if (on) dl_border(ui->d, inset(r, 2, 2), ui->t->text, 6, 1.5f);
            ui_tooltip(ui, id, r, tr(list[i].name));
            ui_access(ui, id, r, "button", tr(list[i].name), NULL);
            if (h.clicked) {
                // 0 means "keep" to the editor; no alpha at all takes the colour away
                Color v = list[i].c ? list[i].c : 0x00000001;
                editor_set_color(e, k ? 0 : v, k ? v : 0);
                ui_popup_close(ui, pop);
                back_to_text(c, ui);
            }
        }
    }
    ui_popup_end(ui);
}

// Two that the icon set does not have, on its grid of 16: a line between lines, a letter struck out
static void own_icon(UI *ui, int id, float x, float y) {
    Color c = with_alpha(ui->t->text, .72f), faint = with_alpha(ui->t->text, .34f);
    if (id == FM_RULE) {
        dl_line(ui->d, x + 3.5f, y + 3.5f, x + 12.5f, y + 3.5f, 1.25f, faint);
        dl_line(ui->d, x + 1.5f, y + 8, x + 14.5f, y + 8, 1.25f, c);
        dl_line(ui->d, x + 3.5f, y + 12.5f, x + 12.5f, y + 12.5f, 1.25f, faint);
    } else {
        dl_line(ui->d, x + 3.5f, y + 3, x + 12.5f, y + 3, 1.25f, c);
        dl_line(ui->d, x + 8, y + 3, x + 8, y + 13, 1.25f, c);
        dl_line(ui->d, x + 2.5f, y + 13, x + 13.5f, y + 5, 1.25f, c);
    }
}
void format_view(Composer *c, UI *ui, Rect r) {
    const Theme *t = ui->t;
    Editor *e = active_editor(c);
    CharStyle st = editor_style(e);
    ParaStyle ps = editor_para(e);
    static const char *const kinds[] = {"Text", "Title", "Heading", "Subheading"};
    int kind = ps.kind >= P_H1 && ps.kind <= P_H3 ? ps.kind - P_H1 + 1 : 0;

    // What fits, by importance
    float para_w = 104, room = r.w - para_w - 4;
    bool in[COUNT(tools)];
    int n = COUNT(tools);
    float need = 0;
    for (int i = 0; i < COUNT(tools); i++) in[i] = true, need += 28 + (tools[i].gap ? 9 : 0);
    bool menu = need > room;
    while (menu && n > 0 && need + 32 > room) {
        int worst = -1;
        for (int i = 0; i < COUNT(tools); i++) if (in[i] && (worst < 0 || tools[i].rank > tools[worst].rank)) worst = i;
        in[worst] = false, n--;
        need -= 28 + (tools[worst].gap ? 9 : 0);
    }

    // The kind of paragraph
    Id pid = comp_id(c, "fmt-para"), align = comp_id(c, "fmt-align"), rest = comp_id(c, "fmt-more");
    float cy = r.y + (r.h - 28) / 2, x = r.x;
    Rect pr = {x, cy, para_w, 28};
    Hit h = ui_hit(ui, pid, pr);
    if (h.hover || ui_menu_is_open(ui, pid)) dl_rect(ui->d, pr, t->hover, 6);
    if (ui_focus_visible(ui, pid)) ui_focus_ring(ui, pr, 6);
    ui_text(ui, (Rect){pr.x + 10, pr.y, pr.w - 32, 28}, T_BODY, t->text2, -1, tr(kinds[kind]));
    dl_icon(ui->d, IC_CHEVRON_DOWN, pr.x + pr.w - 22, pr.y + 7, 14, t->text2);
    ui_tooltip(ui, pid, pr, tr("Style and size"));
    ui_access(ui, pid, pr, "button", tr("Style and size"), tr(kinds[kind]));
    if (h.clicked) ui_menu_open_rect(ui, pid, pr);
    MenuItem para[] = {
        {.label = tr("Text"), .id = FM_TEXT, .checked = !kind, .shortcut = "ctrl+alt+0"}, {.label = tr("Title"), .id = FM_H1, .checked = kind == 1, .shortcut = "ctrl+alt+1"},
        {.label = tr("Heading"), .id = FM_H2, .checked = kind == 2, .shortcut = "ctrl+alt+2"},
        {.label = tr("Subheading"), .id = FM_H3, .checked = kind == 3, .shortcut = "ctrl+alt+3"},
        {0}, {.label = tr("Small"), .id = FM_SMALL, .checked = st.size > 0 && st.size < 14}, {.label = tr("Normal size"), .id = FM_NORMAL, .checked = st.size == 0},
        {.label = tr("Large"), .id = FM_LARGE, .checked = st.size > 16 && st.size < 22}, {.label = tr("Huge"), .id = FM_HUGE, .checked = st.size >= 22},
        {0}, {.label = tr("Indent more"), .id = FM_IN}, {.label = tr("Indent less"), .id = FM_OUT},
    };
    apply(c, ui, ui_menu(ui, pid, para, COUNT(para), false));
    x += para_w + 4;

    for (int i = 0; i < COUNT(tools); i++) {
        if (!in[i]) continue;
        const Tool *k = &tools[i];
        if (k->gap) { dl_rect(ui->d, (Rect){x + 4, cy + 6, 1, 16}, t->line, 0); x += 9; }
        bool on = (k->id == FM_BOLD && st.flags & ST_BOLD) || (k->id == FM_ITALIC && st.flags & ST_ITALIC) || (k->id == FM_UNDER && st.flags & ST_UNDERLINE) ||
                  (k->id == FM_STRIKE && st.flags & ST_STRIKE) || (k->id == FM_BULLET && ps.kind == P_BULLET) || (k->id == FM_NUMBER && ps.kind == P_NUMBER) ||
                  (k->id == FM_QUOTE && ps.kind == P_QUOTE) || (k->id == FM_CODE && (ps.kind == P_CODE || st.flags & ST_CODE));
        Icon ic = k->id == FM_ALIGN && ps.align ? ps.align < 0 ? IC_ALIGN_LEFT : IC_ALIGN_RIGHT : k->id == FM_ALIGN ? IC_ALIGN_LEFT : k->icon;
        if (k->id == FM_ALIGN && ps.align == 0) ic = IC_ALIGN_CENTER;
        Rect b = {x, cy, 28, 28};
        Id id = ui_id(ui, "fmt-%d", k->id);
        const char *tip = strchr(k->tip, '|');
        char text[96];
        snprintf(text, sizeof text, "%s%s", tr(tip ? arena_strndup(&ui->frame, k->tip, (size_t)(tip - k->tip)) : k->tip), tip ? tip : "");
        if (ui_icon_button(ui, id, b, ic, text, BTN_SMALL | (on ? BTN_ON : 0))) {
            if (k->id == FM_COLOR) ui_popup_open(ui, comp_id(c, "colors"), b);
            else if (k->id == FM_ALIGN) ui_menu_open_rect(ui, align, b);
            else if (k->id == FM_TABLE) ui_popup_open(ui, comp_id(c, "table"), b);
            else apply(c, ui, k->id);
        }
        if (k->id == FM_RULE || k->id == FM_CLEAR) own_icon(ui, k->id, b.x + 6, b.y + 6);
        if (k->id == FM_COLOR && st.color >> 24) dl_rect(ui->d, (Rect){b.x + 7, b.y + 23, 14, 2.5f}, st.color, 1);
        x += 28;
    }
    if (menu) {
        Rect b = {x + 2, cy, 28, 28};
        if (ui_icon_button(ui, comp_id(c, "fmt-rest"), b, IC_MORE, tr("More formatting"), BTN_SMALL)) ui_menu_open_rect(ui, rest, b);
        MenuItem m[COUNT(tools)];
        int k = 0;
        for (int i = 0; i < COUNT(tools); i++) if (!in[i]) {
            const char *tip = strchr(tools[i].tip, '|');
            m[k++] = (MenuItem){.label = tr(tip ? arena_strndup(&ui->frame, tools[i].tip, (size_t)(tip - tools[i].tip)) : tools[i].tip), .shortcut = tip ? tip + 1 : NULL,
                                .icon = tools[i].icon, .id = tools[i].id};
        }
        int got = ui_menu(ui, rest, m, k, false);
        if (got == FM_COLOR) ui_popup_open(ui, comp_id(c, "colors"), b);
        else if (got == FM_ALIGN) ui_menu_open_rect(ui, align, b);
        else if (got == FM_TABLE) ui_popup_open(ui, comp_id(c, "table"), b);
        else apply(c, ui, got);
    }
    MenuItem aligns[] = {
        {.label = tr("Left"), .icon = IC_ALIGN_LEFT, .id = FM_LEFT, .checked = ps.align < 0},
        {.label = tr("Centre"), .icon = IC_ALIGN_CENTER, .id = FM_CENTER, .checked = ps.align == 0},
        {.label = tr("Right"), .icon = IC_ALIGN_RIGHT, .id = FM_RIGHT, .checked = ps.align > 0},
    };
    apply(c, ui, ui_menu(ui, align, aligns, COUNT(aligns), false));
    color_popup(c, ui);
}

void format_keys(Composer *c, UI *ui) {
    if (c->d.plain) return;
    static const struct { int key, mods, id; } keys[] = {
        {'x', MOD_CTRL | MOD_SHIFT, FM_STRIKE}, {'7', MOD_CTRL | MOD_SHIFT, FM_NUMBER}, {'8', MOD_CTRL | MOD_SHIFT, FM_BULLET}, {'9', MOD_CTRL | MOD_SHIFT, FM_QUOTE},
        {'e', MOD_CTRL, FM_CODE}, {'\\', MOD_CTRL, FM_CLEAR}, {'0', MOD_CTRL | MOD_ALT, FM_TEXT}, {'1', MOD_CTRL | MOD_ALT, FM_H1},
        {'2', MOD_CTRL | MOD_ALT, FM_H2}, {'3', MOD_CTRL | MOD_ALT, FM_H3},
    };
    for (int i = 0; i < COUNT(keys); i++) if (ui_key(ui, keys[i].key, keys[i].mods)) apply(c, ui, keys[i].id);
}

// ── A link ──────────────────────────────────────────────────────
static bool looks_like_link(const char *s) {
    if (strpbrk(s, " \n\t")) return false;
    return str_istarts(s, "http://") || str_istarts(s, "https://") || str_istarts(s, "mailto:") || str_istarts(s, "www.") || (strchr(s, '@') && strchr(s, '.'));
}
static void whole_link(const char *s, Buf *out) {
    while (*s == ' ') s++;
    if (strstr(s, "://") || str_istarts(s, "mailto:") || str_istarts(s, "tel:")) buf_str(out, s);
    else if (strchr(s, '@') && !strchr(s, '/')) buf_fmt(out, "mailto:%s", s);
    else buf_fmt(out, "https://%s", s);
    while (out->n && out->p[out->n - 1] == ' ') out->p[--out->n] = 0;
}
static void link_clip(const char *mime, const void *data, size_t n, void *user) {
    (void)mime;
    Composer *c = of_user(user);
    if (!c || !data || n > 2000 || c->link_url.n) return;
    char *s = xstrndup(data, n);
    if (looks_like_link(s) && !strchr(s, '@')) { // an address was copied a moment ago: most likely it is meant
        buf_str(&c->link_url, s);
        c->link_fresh = c->link_text.n > 0; // selected as a whole, so that typing replaces it
        compose_redraw(c);
    }
    free(s);
}
void link_open(Composer *c) {
    if (c->d.plain) return;
    Editor *e = active_editor(c);
    editor_selection(e, &c->link_from, &c->link_to);
    if (c->link_from > c->link_to) { int s = c->link_from; c->link_from = c->link_to; c->link_to = s; }
    c->link_text.n = c->link_url.n = 0;
    buf_str(&c->link_text, ""), buf_str(&c->link_url, "");
    editor_selected_text(e, &c->link_text);
    const char *now = editor_style(e).link;
    if (now && (editor_style(e).flags & ST_LINK)) buf_str(&c->link_url, now);
    else if (looks_like_link(c->link_text.p)) buf_str(&c->link_url, c->link_text.p);
    else clip_get((const char *const[]){"text/plain;charset=utf-8", "text/plain", NULL}, link_clip, as_user(c));
    Rect caret = {0};
    editor_word_before(e, NULL, 0, &caret);
    c->link_at = caret;
    c->link_open = c->link_new = true;
}
void link_view(Composer *c, UI *ui) {
    Id pop = comp_id(c, "link");
    if (!c->link_open) return;
    if (c->link_new) {
        ui_popup_open(ui, pop, c->link_at);
        c->link_new = false;
        ui_focus(ui, comp_id(c, c->link_text.n && !c->link_fresh ? "link-url" : "link-text"));
    } else if (c->link_fresh) {
        c->link_fresh = false;
        ui_focus(ui, comp_id(c, "link-url"));
    }
    Rect b;
    if (!ui_popup_is_open(ui, pop) || !ui_popup_begin(ui, pop, 340, 144, &b)) { c->link_open = false; return; }
    Editor *e = active_editor(c);
    int f = 0;
    TextStyle st = ui_type(ui, T_BODY);
    float label_w = MIN(ceilf(MAX(text_width_l(ui->d, st, tr("Address"), -1), text_width_l(ui->d, st, tr("Text"), -1))) + 14, 140);
    for (int i = 0; i < 2; i++) {
        Rect r = {b.x + 12, b.y + 12 + (float)i * 40, b.w - 24, 32};
        ui_text(ui, (Rect){r.x + 2, r.y, label_w - 2, 32}, T_BODY, ui->t->text2, -1, i ? tr("Address") : tr("Text"));
        cut_left(&r, label_w);
        f |= ui_field(ui, comp_id(c, i ? "link-url" : "link-text"), r, i ? &c->link_url : &c->link_text,
                      (FieldOpt){.placeholder = i ? "example.com" : tr("Text of the link"), .select_all_on_focus = i});
    }
    bool have = editor_style(e).flags & ST_LINK, good = c->link_url.n > 2;
    float w = ui_button_width(ui, IC_NONE, tr("Set link"), BTN_PRIMARY);
    Rect foot = {b.x + 12, b.y + b.h - 44, b.w - 24, 32};
    bool set = ui_button(ui, comp_id(c, "link-set"), cut_right(&foot, w), IC_NONE, tr("Set link"), BTN_PRIMARY | (good ? 0 : BTN_DISABLED)) || ((f & FIELD_ENTER) && good);
    bool drop = have && ui_button(ui, comp_id(c, "link-drop"), cut_left(&foot, ui_button_width(ui, IC_NONE, tr("Remove link"), BTN_QUIET)), IC_NONE, tr("Remove link"), BTN_QUIET);
    ui_popup_end(ui);
    if (f & FIELD_ESC) ui_popup_close(ui, pop), c->link_open = false; // a field keeps Esc from the popup it stands in
    if (!set && !drop) return;
    editor_select(e, c->link_from, c->link_to);
    if (set) {
        Buf url = {0}, was = {0};
        whole_link(c->link_url.p, &url);
        editor_selected_text(e, &was);
        const char *text = c->link_text.n ? c->link_text.p : c->link_url.p;
        if (!str_eq(was.p, text)) {
            editor_replace_selection(e, text);
            editor_select(e, c->link_from, c->link_from + (int)strlen(text));
        }
        editor_set_link(e, url.p);
        int end = c->link_from + (int)strlen(text);
        editor_select(e, end, end);
        buf_free(&url), buf_free(&was);
    } else editor_set_link(e, NULL);
    ui_popup_close(ui, pop);
    c->link_open = false;
    back_to_text(c, ui);
}

// ── A table, by pointing at its size ────────────────────────────
void table_view(Composer *c, UI *ui) {
    enum { ROWS = 6, COLS = 8, CELL = 24 };
    Id pop = comp_id(c, "table");
    Rect b;
    static float mx, my; // where the pointer rests: only when it moves does it choose, or the arrows could not
    static Id last;      // the one that was open in the last frame
    if (!ui_popup_is_open(ui, pop)) { if (last == pop) last = 0; return; }
    if (!ui_popup_begin(ui, pop, COLS * CELL + 24, ROWS * CELL + 46, &b)) return;
    int rows = 0, cols = 0;
    Rect grid = {b.x + 12, b.y + 12, COLS * CELL, ROWS * CELL};
    Id id = ui_id(ui, "table-grid");
    Hit h = ui_hit(ui, id, grid);
    ui_focusable(ui, id, grid);
    if (last != pop) ui_focus(ui, id); // the arrows are its own, and not the text's
    int *keys = ui_state(ui, ui_id(ui, "table-size"), 2 * sizeof(int));
    if (!keys[0]) keys[0] = keys[1] = 2;
    if (ui_key(ui, KEY_RIGHT, 0)) keys[1] = MIN(keys[1] + 1, COLS);
    if (ui_key(ui, KEY_LEFT, 0)) keys[1] = MAX(keys[1] - 1, 1);
    if (ui_key(ui, KEY_DOWN, 0)) keys[0] = MIN(keys[0] + 1, ROWS);
    if (ui_key(ui, KEY_UP, 0)) keys[0] = MAX(keys[0] - 1, 1);
    if (last == pop && h.hover && (ui->mx != mx || ui->my != my)) keys[0] = CLAMP((int)((ui->my - grid.y) / CELL) + 1, 1, ROWS), keys[1] = CLAMP((int)((ui->mx - grid.x) / CELL) + 1, 1, COLS);
    rows = keys[0], cols = keys[1], last = pop, mx = ui->mx, my = ui->my;
    for (int y = 0; y < ROWS; y++)
        for (int x = 0; x < COLS; x++) {
            Rect k = {grid.x + (float)x * CELL + 2, grid.y + (float)y * CELL + 2, CELL - 4, CELL - 4};
            bool on = x < cols && y < rows;
            if (on) dl_rect(ui->d, k, ui->t->accent_soft, 3);
            dl_border(ui->d, k, on ? ui->t->accent_line : ui->t->line, 3, 1);
        }
    const char *size = arena_printf(&ui->frame, tr("%d rows, %d columns"), rows, cols);
    ui_text(ui, (Rect){b.x + 14, b.y + b.h - 32, b.w - 28, 24}, T_SMALL, ui->t->text2, -1, size);
    ui_access(ui, id, grid, "grid", tr("Size of the table"), size);
    bool done = h.clicked || ui_key(ui, KEY_ENTER, 0);
    ui_popup_end(ui);
    if (!done) return;
    editor_insert_table(active_editor(c), rows, cols);
    ui_popup_close(ui, pop);
    back_to_text(c, ui);
}
