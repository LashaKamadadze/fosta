// When the box in which a letter or a file is read has died on it, or does not answer (docs/sandbox.md): one sentence, the
// words without their look, or another try. Everything else goes on.
#include "app/reader.h"
#include "sys/box.h"
#include "ui/edit.h"
#include <math.h>

struct Plain { Editor *ed; Buf words; int found, found_end; }; // found: marked by the search and not by anybody

Plain *plain_new(const char *words, size_t n) {
    Plain *p = xcalloc(1, sizeof *p);
    int lines = 2; // one empty line is enough, and none at the top
    for (const char *s = words, *end = s + MIN(n, 256u << 10); s < end;) { // it may be anything
        u32 c = utf8_next(&s, end);
        if (c == '\n' && ++lines > 2) continue;
        if (c > 32) lines = 0;
        if (c == '\n' || c == '\t' || (c >= 32 && !(c >= 0x7F && c < 0xA0) && !(c >= 0x202A && c <= 0x202E) && !(c >= 0x2066 && c <= 0x2069))) buf_utf8(&p->words, c);
    }
    buf_str(&p->words, "");
    p->ed = editor_new(false);
    editor_set_text(p->ed, p->words.p, (int)p->words.n);
    return p;
}
Plain *plain_of(const Email *e) {
    for (const char *s = e->text; s && *s; s++) if ((u8)*s > ' ') return plain_new(e->text, strlen(e->text));
    Buf b = {0};
    if (e->html) html_words(e->html, strlen(e->html), &b);
    Plain *p = plain_new(b.p ? b.p : "", b.n);
    buf_free(&b);
    return p;
}
void plain_free(Plain *p) {
    if (!p) return;
    editor_free(p->ed);
    buf_free(&p->words);
    free(p);
}

static EditOpt look(void) { return (EditOpt){.type = T_READ, .readonly = true, .menu = true, .line_height = 1.5f}; }
float plain_height(UI *ui, Plain *p, float w) { return editor_height(ui, p->ed, w, look()); }
void plain_view(UI *ui, Id id, Plain *p, Rect r, bool letter) {
    editor_view(ui, id, p->ed, r, look(), NULL);
    // Its cursor is for the keyboard. Whoever has marked something with the mouse goes on with the keys of the letter
    if (letter && ui_has_focus(ui, id) && !ui_focus_visible(ui, id) && !ui_hit(ui, id, r).held) reader_focus();
}
bool plain_marked(const Plain *p) {
    int from, to;
    editor_selection(p->ed, &from, &to);
    return from != to && !(from == p->found && to == p->found_end);
}
void plain_mark(Plain *p, bool all) { p->found = p->found_end = 0; editor_select(p->ed, 0, all ? (int)p->words.n : 0); }
void plain_marked_text(const Plain *p, Buf *out) { editor_selected_text(p->ed, out); }
const char *plain_words(const Plain *p) { return p->words.p; }

// Finding: marks the k-th place and says how many there are. y: how far down it stands, for a text as wide as that
int plain_find(UI *ui, Plain *p, const char *needle, int k, float w, float *y) {
    enum { MOST = 1000 };
    int n = 0, from = 0, len = (int)strlen(needle), at, here = -1;
    if (!len) { plain_mark(p, false); return 0; }
    while (n < MOST && (at = editor_find(p->ed, needle, from)) >= from) {
        if (n++ == k) here = at;
        from = at + len;
    }
    if (here < 0) { plain_mark(p, false); return n; }
    editor_find(p->ed, needle, here);
    editor_selection(p->ed, &p->found, &p->found_end);
    TextStyle st = ui_type(ui, T_READ);
    if (y) *y = here ? dl_paragraph(NULL, st, rect(0, 0, w, 0), roundf(st.size * 1.5f), 0, 0, p->words.p, here) : 0;
    return n;
}

// ── The sentence ────────────────────────────────────────────────
const char *lost_why(const char *else_say) { return box_none() ? tr("This computer has no room left to open this. Close a program and try again.") : else_say; }
const char *lost_letter(void) { return lost_why(tr("Something in this letter stopped Fosta from showing it.")); }
static float line_h(UI *ui) { return MAX(22, ceilf(ui_type(ui, T_BODY_BOLD).size * 1.5f)); }
static float plain_w(UI *ui) { return ui_button_width(ui, IC_NONE, tr("Show as plain text"), 0); }
static bool stacked(UI *ui, float w, bool words) { return words && plain_w(ui) + 8 + ui_button_width(ui, IC_REFRESH, tr("Try again"), BTN_QUIET) > w; } // no room beside each other (428)
float lost_height(UI *ui, const char *sentence, float w, bool words) {
    return dl_paragraph(NULL, ui_type(ui, T_BODY_BOLD), rect(0, 0, w, 0), line_h(ui), 0, 0, sentence, -1) + 16 + 32 + (stacked(ui, w, words) ? 40 : 0);
}
LostSay lost_view(UI *ui, Rect r, const char *sentence, bool words, bool centred) {
    TextStyle st = ui_type(ui, T_BODY_BOLD);
    float h = dl_paragraph(ui->d, st, centred ? inset(r, MAX(0, (r.w - text_width_l(ui->d, st, sentence, -1)) / 2 - 1), 0) : r, line_h(ui), 0, ui->t->text, sentence, -1);
    ui_access(ui, ID("lost"), rect(r.x, r.y, r.w, h), "status", sentence, NULL);
    LostSay say = LOST_STAYS;
    int look = words ? BTN_QUIET : 0;
    bool two = stacked(ui, r.w, words);
    float pw = words ? MIN(plain_w(ui), r.w) : 0, aw = MIN(ui_button_width(ui, IC_REFRESH, tr("Try again"), look), r.w), y = r.y + h + 16;
    float x = centred ? roundf(r.x + (r.w - (two ? pw : pw + (words ? 8 : 0) + aw)) / 2) : r.x;
    if (words && ui_button(ui, ID("lost plain"), rect(x, y, pw, 32), IC_NONE, tr("Show as plain text"), 0)) say = LOST_PLAIN;
    if (two) x = centred ? roundf(r.x + (r.w - aw) / 2) : r.x, y += 40;
    else if (words) x += pw + 8;
    if (ui_button(ui, ID("lost again"), rect(x, y, aw, 32), IC_REFRESH, tr("Try again"), look)) say = LOST_AGAIN;
    return say;
}
