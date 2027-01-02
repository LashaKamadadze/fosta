// Between the toolkit and the accessibility bus: what the last frame showed goes
// out to a screen reader, what the reader asks for comes back as a click, a
// focus, a value.
#include "sys/a11y.h"
#include "ui/ui_impl.h"

UIs ui_all;

static void wake(void *user) {
    (void)user;
    for (int i = 0; i < ui_all.n; i++) ui_repaint(ui_all.v[i]);
}
static void act(void *win, u64 id, A11yDo what, double number, int from, int to, void *user) {
    (void)user;
    UI *ui = NULL;
    for (int i = 0; i < ui_all.n; i++) if (ui_all.v[i]->win == win) ui = ui_all.v[i];
    if (!ui || !id) return;
    UIState *s = ui->s;
    if (what == A11Y_FOCUS || what == A11Y_SHOW) {
        for (int i = 0; i < s->nodes.n; i++) if (s->nodes.v[i].id == id) { ui_reveal(ui, s->nodes.v[i].scroll, s->nodes.v[i].r); break; }
        for (int i = 0; i < s->stops.n && what == A11Y_FOCUS; i++) {
            if (s->stops.v[i].id != id) continue;
            ui_set_focus(ui, id, true);
            s->focus_layer = s->stops.v[i].layer;
        }
    } else s->ask = (Ask){.id = id, .what = what == A11Y_SET ? ASK_VALUE : what == A11Y_SELECT ? ASK_SELECT : ASK_CLICK,
                          .number = number, .from = from, .to = to, .until = s->frame + 3};
    ui_repaint(ui);
}
void ui_a11y_open(UI *ui) {
    vec_push(&ui_all, ui);
    a11y_start(wake, act, NULL);
}
void ui_a11y_close(UI *ui) {
    for (int i = 0; i < ui_all.n; i++) if (ui_all.v[i] == ui) { vec_del(&ui_all, i); break; }
    if (!ui_all.n) vec_free(&ui_all);
    a11y_gone(ui->win);
}
void ui_a11y_say(const char *text) { a11y_say(text, false); }
bool ui_access_wanted(UI *ui) { (void)ui; return a11y_active(); }
void ui_access_quiet(UI *ui, Id id) {
    AccessNode *a = ui_node_last(ui, id);
    if (a) a->quiet = true;
}
void ui_access_title(UI *ui, const char *title) { snprintf(ui->s->a11y_title, sizeof ui->s->a11y_title, "%s", title); }
void ui_access_name(UI *ui, Id id, const char *name) {
    AccessNode *a = ui_node_last(ui, id);
    if (a) a->name = arena_strndup(&ui->frame, name, strlen(name));
}
void ui_access_hint(UI *ui, Id id, const char *hint) {
    AccessNode *a = ui_node_last(ui, id);
    if (a) a->hint = arena_strndup(&ui->frame, hint, strlen(hint));
}
void ui_access_active(UI *ui, Id owner, Id node) {
    if (owner) ui->s->about_owner = owner, ui->s->about_node = node;
    else ui->s->about_rest = node;
}
bool ui_asked(UI *ui, Id id, int what) {
    UIState *s = ui->s;
    if (!id || s->ask.id != id || s->ask.what != what || ui_covered(ui)) return false;
    s->ask.id = 0;
    return true;
}

// ── Text ────────────────────────────────────────────────────────
void ui_access_caret(UI *ui, Id id, int caret, int from, int to, int flags) {
    UIState *s = ui->s;
    for (int i = s->nodes.n - 1; i >= 0; i--) {
        AccessNode *a = &s->nodes.v[i];
        if (a->id != id) continue;
        a->caret = caret;
        a->from = from;
        a->to = to;
        a->has_caret = true;
        a->text_flags = flags;
        return;
    }
}
bool ui_access_select(UI *ui, Id id, int *from, int *to) {
    if (!ui_asked(ui, id, ASK_SELECT)) return false;
    *from = ui->s->ask.from;
    *to = ui->s->ask.to;
    return true;
}

// ── What opens over the window ──────────────────────────────────
static const AccessNode *first_of(const UIState *s, Id layer, const char *role) {
    for (int i = 0; i < s->nodes.n; i++) if (s->nodes.v[i].layer == layer && str_eq(s->nodes.v[i].role, role) && s->nodes.v[i].name && *s->nodes.v[i].name) return &s->nodes.v[i];
    return NULL;
}
// A card has nothing that takes the keyboard at once, so nothing would tell that it is there: it is read out, once
static void card_read(UI *ui, Overlay *o) {
    UIState *s = ui->s;
    if (o->told || o->kind != OV_POPUP || !a11y_active()) return;
    const bool inside_it = s->focus && s->focus_layer == o->id;
    Buf all = {0};
    for (int i = 0; i < s->nodes.n && !o->over_field && !inside_it; i++) {
        const AccessNode *a = &s->nodes.v[i];
        static const char *const words[] = {"heading", "label", "paragraph"};
        for (int k = 0; k < COUNT(words); k++) if (a->layer == o->id && str_eq(a->role, words[k]) && *a->name) buf_fmt(&all, "%s%s", all.n ? ". " : "", a->name);
    }
    const bool any = all.n > 0;
    if (any) a11y_say(all.p, false);
    buf_free(&all);
    o->told = any || s->frame > o->born + 1; // in the frame that opens it, it may not have been drawn yet
}

// A "status" is what changes by itself: a sentence below a field, a warning, how far something is. It is read out when it comes
// and when it changes, as soon as it rests, for the keyboard is somewhere else
enum { REST_MS = 700, LIVE_MOST = 32 };
static void live_read(UI *ui, int least) { // least: the lowest layer that is not behind something
    UIState *s = ui->s;
    if (!a11y_active()) { s->live_n = 0; return; }
    int n = 0;
    Live now[LIVE_MOST];
    for (int i = 0; i < s->nodes.n && n < LIVE_MOST; i++) {
        const AccessNode *a = &s->nodes.v[i];
        if (a->quiet || !(str_eq(a->role, "status") || (str_eq(a->role, "alert") && a->layer != LAYER_TOAST)) || (!*a->name && !*a->value)) continue; // a message at the foot is said when it is put there
        // What lies under something waits, and is said when that has gone, if it is new then
        const bool behind = ui_layer_rank(ui, a->layer) < least || ui_hidden(s, a->layer, a->covers, a->r);
        const u64 text = hash_str(a->name) * 31 + hash_str(a->value);
        Live x = {.id = a->id, .text = text, .since = ui->now};
        for (int k = 0; k < s->live_n; k++) if (s->live[k].id == a->id) { if (s->live[k].text == text) x = s->live[k]; else x.told = s->live[k].told; }
        if (behind) { x.since = ui->now, now[n++] = x; continue; }
        const double left = x.since + REST_MS / 1000. - ui->now;
        if (x.told != text && left > 0) ui_repaint_in(ui, left + .01);
        else if (x.told != text) x.told = text, a11y_say(*a->value ? arena_printf(&ui->frame, "%s. %s", a->value, a->name) : a->name, false);
        now[n++] = x;
    }
    memcpy(s->live, now, (size_t)n * sizeof *now);
    s->live_n = n;
}

// ── The frame ───────────────────────────────────────────────────
static A11yNode convert(UI *ui, const AccessNode *a) {
    A11yNode n = {.id = a->id, .r = a->r, .role = a->role, .name = a->name, .value = a->value, .hint = a->hint,
                  .number = a->number, .lo = a->lo, .hi = a->hi, .parent = a->parent};
    bool button = str_eq(a->role, "button");
    if (str_eq(a->role, "menuitem") && str_eq(a->value, "submenu")) n.value = NULL; // for the tests: said it would sound like a part of the name
    else if (str_eq(a->value, "disabled")) { n.flags |= A11Y_DISABLED; n.value = NULL; }
    else if (button && (str_eq(a->value, "on") || str_eq(a->value, "1"))) { n.flags |= A11Y_ON; n.value = NULL; }
    else if (str_eq(a->value, "checked")) n.value = "on";
    if (str_eq(a->role, "combobox") && str_eq(a->name, a->value)) n.value = NULL; // it has no label: its choice names it
    if (str_eq(a->role, "text")) {
        if (!ui_is_text(ui, a->id)) n.role = "paragraph"; // only stands there
        else {
            if (a->has_caret) { n.flags |= A11Y_CARET; n.caret = a->caret; n.from = a->from; n.to = a->to; }
            if (a->text_flags & TEXT_MULTILINE) n.flags |= A11Y_MULTILINE;
            if (a->text_flags & TEXT_READONLY) n.flags |= A11Y_READONLY;
        }
    }
    if (n.value && !*n.value && !ui_is_text(ui, a->id)) n.value = NULL;
    return n;
}
void ui_a11y_frame(UI *ui) {
    UIState *s = ui->s;
    // Behind a dialog or a menu nothing can be reached, so nothing is told
    int least = 0;
    for (int i = 0; i < s->ov.n; i++) if (!s->ov.v[i]->dead && s->ov.v[i]->kind != OV_POPUP) least = i + 1;
    A11yNode *v = arena_alloc(&ui->frame, (size_t)MAX(s->nodes.n, 1) * sizeof *v);
    int n = 0;
    for (int i = 0; i < s->nodes.n; i++) {
        const AccessNode *a = &s->nodes.v[i];
        if (ui_layer_rank(ui, a->layer) < least || ui_hidden(s, a->layer, a->covers, a->r)) continue;
        bool twice = false;
        for (int k = 0; k < n && !twice; k++) twice = v[k].id == a->id;
        if (twice) continue; // two that share an id could not be told apart later either
        v[n] = convert(ui, a);
        const AccessNode *title = str_eq(a->role, "dialog") && !*a->name ? first_of(s, a->id, "heading") : NULL;
        if (title) v[n].name = title->name;
        n++;
    }
    Overlay *top = ui_ov_top(ui);
    if (top) card_read(ui, top);
    live_read(ui, least);
    Id focus = top && top->kind == OV_MENU ? s->menu.sel_node : s->focus;
    if (top && top->kind == OV_MODAL && (!focus || s->focus_layer != top->id)) { // it has come, and nothing in it has the keyboard yet
        focus = top->node;
        for (int i = 0; i < n; i++) if (v[i].id == focus && v[i].value) { // what it asks is said once: as the description of what has the focus it would come twice
            if (!top->shown) top->shown = s->frame, ui_repaint(ui); // first its name goes out, with the focus
            else if (!top->told) a11y_say(v[i].value, false), top->told = true;
            v[i].value = NULL;
        }
    }
    else if (!focus) focus = s->about_rest;
    if (focus && focus == s->about_owner) for (int i = 0; i < n; i++) if (v[i].id == s->about_node) focus = s->about_node;
    a11y_frame(ui->win, *s->a11y_title ? s->a11y_title : win_title(ui->win), ui->w, ui->h, s->win_active, v, n, focus);
}
