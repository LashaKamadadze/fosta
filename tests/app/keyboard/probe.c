// Linked into the program for tests/app/keyboard/run.sh: a script line
// "shot NAME.keys" writes down what the keyboard is on and what it could reach
// instead of taking a picture. Keys go to the newest window, so that letters and
// composers in windows of their own can be walked too.
#include "ui/ui_impl.h"
#include "wl/plat.h"

void __real_ui_begin(UI *ui);
void __real_ui_focus_ring(UI *ui, Rect r, float radius);
void __real_dl_border(DrawList *d, Rect r, Color c, float radius, float width);
bool __real_headless_shot(Window *w, const char *path);
void __real_headless_event(Window *w, const Event *e);

static struct { UI *ui; Window *win; int marks; } known[8]; // marks: focus rings and yellow frames of the last frame
static int now_at;

void __wrap_ui_begin(UI *ui) {
    int free_ = -1;
    now_at = -1;
    for (int i = 0; i < COUNT(known) && now_at < 0; i++) {
        if (known[i].win == ui->win) now_at = i;
        else if (!known[i].ui && free_ < 0) free_ = i;
    }
    if (now_at < 0) now_at = MAX(free_, 0);
    known[now_at].ui = ui;
    known[now_at].win = ui->win;
    known[now_at].marks = 0;
    __real_ui_begin(ui);
}
void __wrap_ui_focus_ring(UI *ui, Rect r, float radius) {
    known[now_at].marks++;
    __real_ui_focus_ring(ui, r, radius);
}
void __wrap_dl_border(DrawList *d, Rect r, Color c, float radius, float width) { // lists frame a row themselves
    if (now_at >= 0 && known[now_at].ui && c == known[now_at].ui->t->accent) known[now_at].marks++;
    __real_dl_border(d, r, c, radius, width);
}
static Window *newest(Window *first) {
    for (Window *w = windows; w; w = w->next) // new ones stand at one end, the main window at the other
        if (w != first && !w->closed) return w;
    return first;
}
void __wrap_headless_event(Window *w, const Event *e) { __real_headless_event(newest(w), e); }

static const AccessNode *node(const UIState *s, Id id) {
    for (int i = 0; i < s->nodes.n; i++) if (s->nodes.v[i].id == id) return &s->nodes.v[i];
    return NULL;
}
static const char *flat(UI *ui, const char *s) { // on one line, and not too long
    char *t = arena_strndup(&ui->frame, s, MIN(strlen(s), 80));
    for (char *p = t; *p; p++) if ((u8)*p < 32) *p = ' ';
    return t;
}
static bool stop(const UIState *s, Id id) {
    for (int i = 0; i < s->stops.n; i++) if (s->stops.v[i].id == id) return true;
    return false;
}
bool __wrap_headless_shot(Window *w, const char *path) {
    w = newest(w);
    if (!str_ends(path, ".keys")) return __real_headless_shot(w, path);
    UI *ui = NULL;
    int marks = 0;
    for (int i = 0; i < COUNT(known); i++) if (known[i].win == w) ui = known[i].ui, marks = known[i].marks;
    char *text = NULL;
    size_t n = 0;
    FILE *f = ui ? open_memstream(&text, &n) : NULL;
    if (!f) return false;
    const UIState *s = ui->s;
    const AccessNode *on = node(s, s->focus);
    int least = 0;
    for (int i = 0; i < s->ov.n; i++) if (!s->ov.v[i]->dead && (s->ov.v[i]->kind != OV_POPUP || !s->ov.v[i]->over_field)) least = i + 1; // a list of completions leaves the rest usable
    const Overlay *top = ui_ov_top(ui);
    // id, seen, mark, typing, stop, menu open, role, name
    const AccessNode *entry = top && top->kind == OV_MENU ? node(s, s->menu.sel_node) : NULL; // of a menu: what Enter would take
    fprintf(f, "FOCUS\t%lx\t%d\t%d\t%d\t%d\t%d\t%s\t%s\t%s\t%lx@%.0f\n", s->focus, s->focus_vis, marks, ui_typing(ui), stop(s, s->focus), top && top->kind == OV_MENU,
            on ? on->role : "", on ? flat(ui, on->name) : "", entry ? flat(ui, entry->name) : "", entry ? entry->id : 0, entry ? entry->r.x : 0.f);
    for (int i = 0; i < s->nodes.n; i++) {
        const AccessNode *a = &s->nodes.v[i];
        if (ui_layer_rank(ui, a->layer) < least || ui_hidden(s, a->layer, a->covers, a->r)) continue; // behind a dialog, or under what lies over it in the window
        fprintf(f, "NODE\t%lx\t%d\t%.0f,%.0f,%.0f,%.0f\t%s\t%s\t%s\n", a->id, stop(s, a->id), a->r.x, a->r.y, a->r.w, a->r.h, str_eq(a->role, "text") && !ui_is_text(ui, a->id) ? "paragraph" : a->role, str_eq(a->value, "disabled") ? "off" : str_eq(a->value, "submenu") ? "sub" : "", flat(ui, a->name));
    }
    fclose(f);
    bool ok = write_chosen(path, text, n, 0600); // the program itself may write only into its own folders
    free(text);
    return ok;
}
