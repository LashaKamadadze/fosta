// The accessibility bus. Each frame's widgets are compared with the ones told
// before; what differs goes out as events, the rest waits to be asked for.
#include "base/loop.h"
#include "sys/a11y.h"
#include "sys/parts.h"
#include <math.h>

#define LAUNCHER "org.a11y.Bus"
#define LAUNCHER_PATH "/org/a11y/bus"
#define REGISTRY "org.a11y.atspi.Registry"
#define A_(name) "org.a11y.atspi." name
#define BASE "/org/a11y/atspi/accessible/"
#define ROOT BASE "root"

enum { MAX_NODES = 20000, MAX_WINDOWS = 64 };
static const double interval = 0.1; // between two comparisons, unless the focus or its text changed

// ── What a role is ──────────────────────────────────────────────
enum { CAN_CLICK = 1, CAN_FOCUS = 2, CHECKS = 4, SELECTS = 8, EDITS = 16, IS_TEXT = 32, SECRET = 64, MODAL = 128 };
typedef struct { const char *name; int number; const char *spoken; int does; } Role;
static const Role roles[] = {
    {"button", 43, "button", CAN_CLICK | CAN_FOCUS}, {"toggle", 62, "toggle button", CAN_CLICK | CAN_FOCUS | CHECKS},
    {"switch", 130, "switch", CAN_CLICK | CAN_FOCUS | CHECKS}, {"checkbox", 7, "check box", CAN_CLICK | CAN_FOCUS | CHECKS},
    {"radio", 44, "radio button", CAN_CLICK | CAN_FOCUS | CHECKS}, {"link", 88, "link", CAN_CLICK | CAN_FOCUS},
    {"text", 79, "entry", CAN_FOCUS | EDITS | IS_TEXT}, {"password", 40, "password text", CAN_FOCUS | EDITS | IS_TEXT | SECRET},
    {"label", 29, "label", IS_TEXT}, {"paragraph", 73, "paragraph", IS_TEXT}, {"heading", 83, "heading", IS_TEXT},
    {"list", 31, "list", CAN_FOCUS}, {"listitem", 32, "list item", CAN_CLICK | CAN_FOCUS | SELECTS}, {"listbox", 98, "list box", CAN_FOCUS},
    {"option", 32, "list item", CAN_CLICK | CAN_FOCUS | SELECTS}, {"menu", 33, "menu", 0}, {"menuitem", 35, "menu item", CAN_CLICK | CAN_FOCUS | SELECTS},
    {"tab", 37, "page tab", CAN_CLICK | CAN_FOCUS | SELECTS}, {"tablist", 38, "page tab list", 0}, {"toolbar", 63, "tool bar", 0},
    {"tree", 65, "tree", CAN_FOCUS}, {"treeitem", 91, "tree item", CAN_CLICK | CAN_FOCUS | SELECTS}, {"grid", 55, "table", CAN_FOCUS},
    {"table", 55, "table", CAN_FOCUS}, {"cell", 56, "table cell", CAN_CLICK | CAN_FOCUS | SELECTS}, {"image", 27, "image", 0},
    {"stamp", 27, "image", 0}, {"progress", 42, "progress bar", 0}, {"slider", 51, "slider", CAN_FOCUS}, {"scrollbar", 48, "scroll bar", 0},
    {"splitter", 53, "split pane", CAN_FOCUS}, {"separator", 50, "separator", 0}, {"dialog", 16, "dialog", MODAL}, {"alert", 2, "alert", 0},
    {"status", 54, "status bar", 0}, {"tooltip", 64, "tool tip", 0}, {"article", 109, "article", 0}, {"document", 96, "email", IS_TEXT},
    {"event", 32, "list item", CAN_CLICK | CAN_FOCUS | SELECTS}, {"file", 32, "list item", CAN_CLICK | CAN_FOCUS},
    {"token", 43, "button", CAN_CLICK | CAN_FOCUS}, {"group", 99, "grouping", 0}, {"combobox", 11, "combo box", CAN_CLICK | CAN_FOCUS},
    {"calendar", 5, "calendar", CAN_FOCUS}, {"panel", 39, "panel", 0}, // the last one stands for unknown names
};
static const Role *role_of(const char *name) {
    char plain[24];
    size_t n = 0;
    for (const char *s = name ? name : ""; *s && n < sizeof plain - 1; s++) if (*s != ' ' && *s != '-') plain[n++] = *s;
    plain[n] = 0;
    for (int i = 0; i < COUNT(roles); i++) if (!strcmp(roles[i].name, plain)) return &roles[i];
    return &roles[COUNT(roles) - 1];
}

// Bits of the state set, by their numbers in AT-SPI
enum {
    ST_ACTIVE = 1, ST_CHECKED = 4, ST_EDITABLE = 7, ST_ENABLED = 8, ST_EXPANDABLE = 9, ST_EXPANDED = 10, ST_FOCUSABLE = 11, ST_FOCUSED = 12, ST_MODAL = 16,
    ST_MULTI_LINE = 17, ST_SELECTABLE = 22, ST_SELECTED = 23, ST_SENSITIVE = 24, ST_SHOWING = 25, ST_SINGLE_LINE = 26, ST_VISIBLE = 30, ST_INDETERMINATE = 32,
    ST_SELECTABLE_TEXT = 38, ST_CHECKABLE = 41, ST_READ_ONLY = 43
};
#define BIT(n) ((u64)1 << (n))
static const struct { int bit; const char *name; } state_names[] = { // those that change while a widget lives
    {ST_ACTIVE, "active"}, {ST_CHECKED, "checked"}, {ST_EDITABLE, "editable"}, {ST_ENABLED, "enabled"}, {ST_EXPANDABLE, "expandable"},
    {ST_EXPANDED, "expanded"}, {ST_SELECTED, "selected"}, {ST_SENSITIVE, "sensitive"}, {ST_SHOWING, "showing"}, {ST_INDETERMINATE, "indeterminate"},
    {ST_READ_ONLY, "read-only"}, {ST_FOCUSED, "focused"}, // last: the reader speaks the widget as it is by then
};

// ── What we know ────────────────────────────────────────────────
typedef struct {
    u64 id, parent, states;
    Rect r;
    const Role *role;
    const char *name, *hint, *text; // text NULL: it has none
    int level, caret, from, to;     // offsets in bytes
    double number, lo, hi;
    int index, children;            // place in the parent; how many of its own
    int seen;                       // while comparing: the last old place among its children
} Node;
typedef struct { Arena a; Vec(Node) v; int *map; int size; float w, h; bool active; const char *title; u64 focus; } Frame;
typedef struct { void *key; int no; Frame now, next; bool told, waiting; double at; } Win;

static struct {
    void (*wake)(void *);
    A11yAct act;
    void *user;
    Bus *bus;                       // the accessibility bus
    bool started, on;               // on: somebody listens
    bool status_known;
    int retry, flush;               // timers
    char *parent_name, *parent_path; // the desktop we hang in
    i32 app_id;
    Vec(Win *) wins;
    int next_no;
} A;

static Node *node_by_id(const Frame *f, u64 id) {
    if (!f->size) return NULL;
    for (u32 i = (u32)hash_bytes(&id, 8, 7);; i++) {
        int at = f->map[i & (u32)(f->size - 1)];
        if (at < 0) return NULL;
        if (f->v.v[at].id == id) return &f->v.v[at];
    }
}
static void frame_free(Frame *f) {
    arena_free(&f->a);
    vec_free(&f->v);
    free(f->map);
    *f = (Frame){0};
}
static bool says_on(const char *v) {
    return v && (!strcmp(v, "1") || str_ieq(v, "on") || str_ieq(v, "selected") || str_ieq(v, "checked") || str_ieq(v, "true") || !strcmp(v, say("On")));
}
static const char *keep(Frame *f, const char *s) { return arena_strndup(&f->a, s ? s : "", s ? strlen(s) : 0); }
static const char *bullets(Frame *f, const char *s) {
    Buf b = {0};
    buf_str(&b, "");
    for (const char *p = s ? s : "", *end = p + strlen(p); p < end;) { utf8_next(&p, end); buf_str(&b, "•"); }
    const char *out = keep(f, b.p);
    buf_free(&b);
    return out;
}
static u64 states_of(const Frame *f, const A11yNode *n, const Role *role) {
    int does = role->does;
    bool on = n->flags & A11Y_ON || says_on(n->value), mixed = n->value && (!strcmp(n->value, "2") || str_ieq(n->value, "mixed"));
    u64 s = BIT(ST_VISIBLE);
    if (!(n->flags & A11Y_DISABLED)) s |= BIT(ST_ENABLED) | BIT(ST_SENSITIVE);
    if (n->r.w > 0 && n->r.h > 0 && n->r.x < f->w && n->r.y < f->h && n->r.x + n->r.w > 0 && n->r.y + n->r.h > 0) s |= BIT(ST_SHOWING);
    if (does & CAN_FOCUS) s |= BIT(ST_FOCUSABLE);
    if (does & CHECKS) s |= BIT(ST_CHECKABLE) | (on ? BIT(ST_CHECKED) : 0) | (mixed ? BIT(ST_INDETERMINATE) : 0);
    // "Not selected" is said of whatever could be: only where some of the others are, and the view says so. A row the arrows come to is no choice
    if (does & SELECTS) s |= on ? BIT(ST_SELECTABLE) | BIT(ST_SELECTED) : str_eq(n->value, "unselected") ? BIT(ST_SELECTABLE) : 0;
    if (does & EDITS) s |= (n->flags & A11Y_READONLY ? BIT(ST_READ_ONLY) : BIT(ST_EDITABLE)) | BIT(ST_SELECTABLE_TEXT) |
                           BIT(n->flags & A11Y_MULTILINE ? ST_MULTI_LINE : ST_SINGLE_LINE);
    if (does & MODAL) s |= BIT(ST_MODAL);
    if (n->flags & A11Y_EXPANDABLE) s |= BIT(ST_EXPANDABLE) | (n->flags & A11Y_EXPANDED ? BIT(ST_EXPANDED) : 0);
    if (n->id == f->focus) s |= BIT(ST_FOCUSED) | BIT(ST_FOCUSABLE);
    return s;
}
static void add_node(Frame *f, const A11yNode *n) {
    u32 slot = (u32)hash_bytes(&n->id, 8, 7);
    while (f->map[slot & (u32)(f->size - 1)] >= 0)
        if (f->v.v[f->map[slot++ & (u32)(f->size - 1)]].id == n->id) return; // the first one counts
    const Role *role = role_of(n->role);
    Node x = {.id = n->id, .r = n->r, .role = role, .states = states_of(f, n, role), .name = keep(f, n->name), .level = n->level,
              .number = n->number, .lo = n->lo, .hi = n->hi};
    if (role->does & SECRET) x.text = bullets(f, n->value);
    else if (role->does & EDITS) x.text = keep(f, n->value);
    else if (role->does & IS_TEXT) x.text = n->value && *n->value ? keep(f, n->value) : x.name;
    bool state = role->does & (CHECKS | SELECTS) && (!n->value || says_on(n->value) || !strcmp(n->value, "0") || !strcmp(n->value, "2") ||
                 str_ieq(n->value, "off") || str_ieq(n->value, "mixed") || str_eq(n->value, "unselected") || !strcmp(n->value, say("Off")));
    char number[32];
    snprintf(number, sizeof number, "%g", n->number);
    const char *more = x.text || state || (n->lo < n->hi && str_eq(n->value, number)) ? NULL : n->value, *hint = str_eq(n->hint, n->name) ? NULL : n->hint; // "unread", "3 of 10 GB"
    x.hint = more && *more ? hint && *hint ? arena_printf(&f->a, "%s, %s", more, hint) : keep(f, more) : keep(f, hint);
    if (x.text && n->flags & A11Y_CARET) {
        int len = (int)strlen(x.text), k = role->does & SECRET ? 3 : 1; // bullets are three bytes, and passwords mostly plain
        x.caret = CLAMP(n->caret, 0, len / k) * k;
        x.from = CLAMP(MIN(n->from, n->to), 0, len / k) * k;
        x.to = CLAMP(MAX(n->from, n->to), 0, len / k) * k;
    }
    Node *up = n->parent && n->parent != n->id ? node_by_id(f, n->parent) : NULL;
    x.parent = up ? up->id : 0;
    f->map[slot & (u32)(f->size - 1)] = f->v.n;
    vec_push(&f->v, x);
}
static void frame_fill(Frame *f, const char *title, float w, float h, bool active, const A11yNode *nodes, int n, u64 focus) {
    arena_reset(&f->a);
    f->v.n = 0;
    n = MIN(n, MAX_NODES);
    int size = 16;
    while (size < n * 2) size *= 2;
    if (size != f->size) f->map = xrealloc(f->map, sizeof(int) * (size_t)size), f->size = size;
    memset(f->map, 255, sizeof(int) * (size_t)size);
    f->w = w; f->h = h; f->active = active; f->focus = focus;
    f->title = keep(f, title);
    for (int i = 0; i < n; i++) if (nodes[i].id) add_node(f, &nodes[i]);
    int top = 0;
    for (int i = 0; i < f->v.n; i++) {
        Node *up = f->v.v[i].parent ? node_by_id(f, f->v.v[i].parent) : NULL;
        f->v.v[i].index = up ? up->children++ : top++;
    }
}

// ── Paths ───────────────────────────────────────────────────────
static void path_of(char out[80], const Win *w, const Node *n) {
    if (!w) snprintf(out, 80, ROOT);
    else if (!n) snprintf(out, 80, BASE "w%d", w->no);
    else snprintf(out, 80, BASE "w%d_%llx", w->no, (unsigned long long)n->id);
}
static struct Target { Win *w; Node *n; } target; // of the call being answered; both NULL: the application
static void put_ref(Msg *m, const Win *w, const Node *n) {
    char p[80];
    path_of(p, w, n);
    msg_put(m, "(so)", bus_name(A.bus), p);
}
static void put_null(Msg *m) { msg_put(m, "(so)", "", "/org/a11y/atspi/null"); }

// ── Events ──────────────────────────────────────────────────────
static Msg *event(const Win *w, const Node *n, const char *iface, const char *member, const char *detail, int d1, int d2) {
    char p[80];
    path_of(p, w, n);
    Msg *m = msg_signal(p, iface, member);
    msg_put(m, "sii", detail, d1, d2);
    return m;
}
static void finish(Msg *m) {
    msg_put(m, "a{sv}");
    bus_send(A.bus, m);
}
#define OBJECT_ A_("Event.Object")
static void state_event(const Win *w, const Node *n, const char *name, bool on) {
    Msg *m = event(w, n, OBJECT_, "StateChanged", name, on, 0);
    msg_put(m, "v", "i", 0);
    finish(m);
}
static void text_prop_event(const Win *w, const Node *n, const char *prop, const char *v) {
    Msg *m = event(w, n, OBJECT_, "PropertyChange", prop, 0, 0);
    msg_put(m, "v", "s", v);
    finish(m);
}
static void window_event(const Win *w, const char *member) {
    Msg *m = event(w, NULL, A_("Event.Window"), member, "", 0, 0);
    msg_put(m, "v", "s", w->now.title ? w->now.title : "");
    finish(m);
}
static void child_event(const Win *w, const Frame *f, const Node *n, bool added) { // n NULL: the window under the application
    const Node *up = n && n->parent ? node_by_id(f, n->parent) : NULL;
    int index = n ? n->index : 0;
    for (int i = 0; !n && i < A.wins.n; i++) if (A.wins.v[i] == w) index = i;
    Msg *m = event(n ? w : NULL, up, OBJECT_, "ChildrenChanged", added ? "add" : "remove", index, 0);
    msg_open_variant(m, "(so)");
    put_ref(m, w, n);
    msg_close(m);
    finish(m);
}
static int chars(const char *s, int bytes) { // characters in the first bytes of s
    int n = 0;
    for (int i = 0; i < bytes && s[i]; i++) n += ((u8)s[i] & 0xC0) != 0x80;
    return n;
}
static void text_event(const Win *w, const Node *n, const char *what, const char *s, int from, int to) {
    if (from >= to) return;
    char *part = xstrndup(s + from, (size_t)(to - from));
    Msg *m = event(w, n, OBJECT_, "TextChanged", what, chars(s, from), chars(part, to - from));
    msg_put(m, "v", "s", part);
    finish(m);
    free(part);
}
static void compare_text(const Win *w, const Node *n, const char *old) {
    const char *s = n->text;
    int a = 0, on = (int)strlen(old), sn = (int)strlen(s), oe = on, se = sn;
    while (s[a] && s[a] == old[a]) a++;
    while (a > 0 && ((u8)s[a] & 0xC0) == 0x80) a--;
    while (a > 0 && ((u8)old[a] & 0xC0) == 0x80) a--;
    while (oe > a && se > a && old[oe - 1] == s[se - 1]) oe--, se--;
    while (se < sn && ((u8)s[se] & 0xC0) == 0x80) oe++, se++;
    text_event(w, n, "delete", old, a, oe);
    text_event(w, n, "insert", s, a, se);
}
static void compare_node(const Win *w, const Node *n, const Node *old) {
    if (strcmp(n->name, old->name)) text_prop_event(w, n, "accessible-name", n->name);
    if (strcmp(n->hint, old->hint)) text_prop_event(w, n, "accessible-description", n->hint);
    if (n->text && old->text && strcmp(n->text, old->text)) compare_text(w, n, old->text);
    if (n->lo < n->hi && n->number != old->number) {
        Msg *m = event(w, n, OBJECT_, "PropertyChange", "accessible-value", 0, 0);
        msg_put(m, "v", "d", n->number);
        finish(m);
    }
    u64 changed = n->states ^ old->states;
    for (int i = 0; changed && i < COUNT(state_names); i++)
        if (changed & BIT(state_names[i].bit)) state_event(w, n, state_names[i].name, n->states >> state_names[i].bit & 1);
    if (!n->text || !(n->role->does & EDITS)) return;
    bool now_selected = n->from < n->to, was = old->text && old->from < old->to;
    if (!old->text || n->caret != old->caret) {
        Msg *m = event(w, n, OBJECT_, "TextCaretMoved", "", chars(n->text, n->caret), 0);
        msg_put(m, "v", "i", 0);
        finish(m);
    }
    if ((now_selected || was) && (n->from != old->from || n->to != old->to)) {
        Msg *m = event(w, n, OBJECT_, "TextSelectionChanged", "", 0, 0);
        msg_put(m, "v", "i", 0);
        finish(m);
    }
}
// Moves the waiting frame into place and tells the differences
static void publish(Win *w) {
    Frame old = w->now;
    w->now = w->next;
    w->next = (Frame){0};
    w->waiting = false;
    w->at = now_s();
    Frame *f = &w->now;
    if (!w->told) {
        w->told = true;
        child_event(w, f, NULL, true);
        window_event(w, "Create");
        if (f->active) window_event(w, "Activate"), state_event(w, NULL, "active", true);
        const Node *n = node_by_id(f, f->focus);
        if (n) state_event(w, n, "focused", true);
        w->next = old; // its memory
        return;
    }
    if (strcmp(f->title, old.title)) text_prop_event(w, NULL, "accessible-name", f->title);
    for (int i = old.v.n - 1; i >= 0; i--) { // from the end, so that the places told are still right
        const Node *n = &old.v.v[i];
        if (!node_by_id(f, n->id) && (!n->parent || node_by_id(f, n->parent))) child_event(w, &old, n, false);
    }
    int seen = -1; // among the window's own
    for (int i = 0; i < f->v.n; i++) f->v.v[i].seen = -1;
    for (int i = 0; i < f->v.n; i++) {
        Node *n = &f->v.v[i], *was = node_by_id(&old, n->id), *up = n->parent ? node_by_id(f, n->parent) : NULL;
        int *last = up ? &up->seen : &seen;
        bool stays = was && was->parent == n->parent && was->index > *last;
        if (stays) *last = was->index;
        else {
            if (was) child_event(w, &old, was, false); // moved
            if (!up || node_by_id(&old, up->id)) child_event(w, f, n, true);
        }
        if (was) compare_node(w, n, was);
        else if (n->states & BIT(ST_FOCUSED)) state_event(w, n, "focused", true);
    }
    if (f->active != old.active) window_event(w, f->active ? "Activate" : "Deactivate"), state_event(w, NULL, "active", f->active);
    w->next = old;
}
static bool in_a_hurry(const Win *w) {
    const Frame *a = &w->now, *b = &w->next;
    if (!w->told || a->focus != b->focus || a->active != b->active) return true;
    const Node *x = node_by_id(a, a->focus), *y = node_by_id(b, b->focus);
    return x && y && (!str_eq(x->text, y->text) || x->caret != y->caret || x->from != y->from || x->to != y->to || x->states != y->states ||
        x->number != y->number);
}
static void flush(void *user) {
    (void)user;
    A.flush = 0;
    for (int i = 0; i < A.wins.n; i++) if (A.wins.v[i]->waiting) publish(A.wins.v[i]);
}

// ── Accessible ──────────────────────────────────────────────────
static const Frame *frame(void) { return &target.w->now; }
static Node *child_at(const Win *w, const Node *up, int index) {
    for (int i = up ? (int)(up - w->now.v.v) + 1 : 0; i < w->now.v.n; i++) {
        Node *n = &w->now.v.v[i];
        if (n->index == index && n->parent == (up ? up->id : 0)) return n;
    }
    return NULL;
}
static int child_count(void) {
    if (!target.w) return A.wins.n;
    if (target.n) return target.n->children;
    int n = 0;
    for (int i = 0; i < frame()->v.n; i++) n += !frame()->v.v[i].parent;
    return n;
}
static void p_one(Call *c) { msg_put(c->out, "u", 1u); }
static void p_name(Call *c) { msg_put(c->out, "s", target.n ? target.n->name : target.w ? frame()->title : APP_NAME); }
static void p_description(Call *c) { msg_put(c->out, "s", target.n ? target.n->hint : ""); }
static void p_nothing(Call *c) { msg_put(c->out, "s", ""); }
static void p_parent(Call *c) {
    if (target.n) put_ref(c->out, target.w, target.n->parent ? node_by_id(frame(), target.n->parent) : NULL);
    else if (target.w) put_ref(c->out, NULL, NULL);
    else if (A.parent_name) msg_put(c->out, "(so)", A.parent_name, A.parent_path);
    else put_null(c->out);
}
static void p_child_count(Call *c) { msg_put(c->out, "i", child_count()); }
static void p_locale(Call *c) {
    const char *l = getenv("LC_ALL");
    if (!l || !*l) l = getenv("LANG");
    msg_put(c->out, "s", l && *l ? l : "C");
}
static void p_id(Call *c) {
    char id[32] = "";
    if (target.n) snprintf(id, sizeof id, "%llx", (unsigned long long)target.n->id);
    msg_put(c->out, "s", id);
}
static void m_child(Call *c) {
    i32 i;
    if (!rd_get(&c->in, "i", &i)) return;
    const Node *n = target.w && i >= 0 ? child_at(target.w, target.n, i) : NULL;
    if (!target.w && i >= 0 && i < A.wins.n) put_ref(c->out, A.wins.v[i], NULL);
    else if (n) put_ref(c->out, target.w, n);
    else put_null(c->out);
}
static void m_children(Call *c) {
    msg_open_array(c->out, "(so)");
    for (int i = 0; !target.w && i < A.wins.n; i++) put_ref(c->out, A.wins.v[i], NULL);
    for (int i = 0; target.w && i < frame()->v.n; i++) {
        const Node *n = &frame()->v.v[i];
        if (n->parent == (target.n ? target.n->id : 0)) put_ref(c->out, target.w, n);
    }
    msg_close(c->out);
}
static void m_index(Call *c) {
    int at = target.n ? target.n->index : -1;
    for (int i = 0; !target.n && i < A.wins.n; i++) if (A.wins.v[i] == target.w) at = i;
    msg_put(c->out, "i", at);
}
static void m_relations(Call *c) { msg_put(c->out, "a(ua(so))"); }
static void m_role(Call *c) { msg_put(c->out, "u", (u32)(target.n ? target.n->role->number : target.w ? 23 : 75)); }
static void m_role_name(Call *c) { msg_put(c->out, "s", target.n ? target.n->role->spoken : target.w ? "frame" : "application"); }
static u64 states(void) {
    if (target.n) return target.n->states;
    u64 s = BIT(ST_ENABLED) | BIT(ST_SENSITIVE) | BIT(ST_VISIBLE) | BIT(ST_SHOWING);
    return target.w && frame()->active ? s | BIT(ST_ACTIVE) : s;
}
static void m_states(Call *c) {
    msg_open_array(c->out, "u");
    msg_put(c->out, "uu", (u32)states(), (u32)(states() >> 32));
    msg_close(c->out);
}
static void m_attributes(Call *c) {
    msg_open_array(c->out, "{ss}");
    msg_open_struct(c->out, NULL);
    msg_put(c->out, "ss", "toolkit", "fosta");
    msg_close(c->out);
    if (target.n && target.n->level > 0) {
        char level[16];
        snprintf(level, sizeof level, "%d", target.n->level);
        msg_open_struct(c->out, NULL);
        msg_put(c->out, "ss", "level", level);
        msg_close(c->out);
    }
    msg_close(c->out);
}
static void m_application(Call *c) { put_ref(c->out, NULL, NULL); }
static const Iface *const *ifaces_here(void);
static void m_interfaces(Call *c) {
    msg_open_array(c->out, "s");
    for (const Iface *const *f = ifaces_here(); *f; f++) msg_put(c->out, "s", (*f)->name);
    msg_close(c->out);
}
static const Iface accessible = {A_("Accessible"),
    (const Method[]){{"GetChildAtIndex", "i", "(so)", "index child", m_child}, {"GetChildren", "", "a(so)", "children", m_children},
        {"GetIndexInParent", "", "i", "index", m_index}, {"GetRelationSet", "", "a(ua(so))", "relations", m_relations}, {"GetRole", "", "u", "role", m_role},
        {"GetRoleName", "", "s", "name", m_role_name}, {"GetLocalizedRoleName", "", "s", "name", m_role_name}, {"GetState", "", "au", "states", m_states},
        {"GetAttributes", "", "a{ss}", "attributes", m_attributes}, {"GetApplication", "", "(so)", "application", m_application},
        {"GetInterfaces", "", "as", "interfaces", m_interfaces}, {0}},
    (const Prop[]){{"version", "u", p_one}, {"Name", "s", p_name}, {"Description", "s", p_description}, {"Parent", "(so)", p_parent},
        {"ChildCount", "i", p_child_count}, {"Locale", "s", p_locale}, {"AccessibleId", "s", p_id}, {"HelpText", "s", p_nothing}, {0}}, NULL};

// ── Application ─────────────────────────────────────────────────
static void p_toolkit(Call *c) { msg_put(c->out, "s", "fosta"); }
static void p_version(Call *c) { msg_put(c->out, "s", "1"); }
static void p_spec(Call *c) { msg_put(c->out, "s", "2.1"); }
static void p_app_id(Call *c) { msg_put(c->out, "i", A.app_id); }
static void s_app_id(Call *c) { rd_get(&c->in, "i", &A.app_id); }
static void m_locale(Call *c) { p_locale(c); }
static void m_no_address(Call *c) { msg_put(c->out, "s", ""); }
static const Iface application = {A_("Application"),
    (const Method[]){{"GetLocale", "u", "s", "lctype locale", m_locale}, {"GetApplicationBusAddress", "", "s", "address", m_no_address}, {0}},
    (const Prop[]){{"ToolkitName", "s", p_toolkit}, {"Version", "s", p_version}, {"ToolkitVersion", "s", p_version}, {"AtspiVersion", "s", p_spec},
        {"InterfaceVersion", "u", p_one}, {"Id", "i", p_app_id, s_app_id}, {0}}, NULL};

// ── Component ───────────────────────────────────────────────────
// Wayland tells no window where it is on the screen, so "screen" is the window too, as in GTK
enum { TO_PARENT = 2 };
static Rect extents(u32 type) {
    if (!target.w) return (Rect){0};
    Rect r = target.n ? target.n->r : rect(0, 0, frame()->w, frame()->h);
    const Node *up = type == TO_PARENT && target.n && target.n->parent ? node_by_id(frame(), target.n->parent) : NULL;
    if (up) r.x -= up->r.x, r.y -= up->r.y;
    return r;
}
static int px(float v) { return v > -1e8f && v < 1e8f ? (int)lroundf(v) : 0; }
static void m_contains(Call *c) {
    i32 x, y;
    u32 type;
    if (rd_get(&c->in, "iiu", &x, &y, &type)) msg_put(c->out, "b", inside(extents(type), (float)x, (float)y));
}
static void m_at_point(Call *c) {
    i32 x, y;
    u32 type;
    if (!rd_get(&c->in, "iiu", &x, &y, &type)) return;
    Rect here = extents(0);
    float px_ = (float)x + (type == TO_PARENT ? here.x : 0), py = (float)y + (type == TO_PARENT ? here.y : 0);
    for (int i = target.w ? frame()->v.n - 1 : -1; i >= 0; i--) // the topmost
        if (inside(frame()->v.v[i].r, px_, py)) { put_ref(c->out, target.w, &frame()->v.v[i]); return; }
    if (target.w && inside(here, px_, py)) put_ref(c->out, target.w, target.n);
    else put_null(c->out);
}
static void put_rect(Msg *m, Rect r) { msg_put(m, "iiii", px(r.x), px(r.y), px(r.w), px(r.h)); }
static void m_extents(Call *c) {
    u32 type;
    if (!rd_get(&c->in, "u", &type)) return;
    Rect r = extents(type);
    msg_put(c->out, "(iiii)", px(r.x), px(r.y), px(r.w), px(r.h));
}
static void m_position(Call *c) {
    u32 type;
    if (rd_get(&c->in, "u", &type)) msg_put(c->out, "ii", px(extents(type).x), px(extents(type).y));
}
static void m_size(Call *c) { msg_put(c->out, "ii", px(extents(0).w), px(extents(0).h)); }
static void m_layer(Call *c) { msg_put(c->out, "u", target.n ? 3u : 7u); }
static void m_z(Call *c) { msg_put(c->out, "n", -1); }
static void m_alpha(Call *c) { msg_put(c->out, "d", 1.0); }
static void m_no(Call *c) { msg_put(c->out, "b", 0); }
static void act(Call *c, bool can, A11yDo what, double number, int from, int to) {
    // Answered first: what it does may take the widget away
    struct Target t = target;
    msg_put(c->out, "b", can);
    if (can && A.act) A.act(t.w->key, t.n->id, what, number, from, to, A.user);
}
static bool sensitive(void) { return target.n && target.n->states & BIT(ST_SENSITIVE); }
static void m_grab(Call *c) { act(c, sensitive() && target.n->states & BIT(ST_FOCUSABLE), A11Y_FOCUS, 0, 0, 0); }
static void m_scroll(Call *c) { act(c, target.n != NULL, A11Y_SHOW, 0, 0, 0); }
static const Iface component = {A_("Component"),
    (const Method[]){{"Contains", "iiu", "b", "x y coord_type contains", m_contains},
        {"GetAccessibleAtPoint", "iiu", "(so)", "x y coord_type accessible", m_at_point},
        {"GetExtents", "u", "(iiii)", "coord_type extents", m_extents}, {"GetPosition", "u", "ii", "coord_type x y", m_position},
        {"GetSize", "", "ii", "width height", m_size}, {"GetLayer", "", "u", "layer", m_layer}, {"GetMDIZOrder", "", "n", "order", m_z},
        {"GrabFocus", "", "b", "done", m_grab}, {"GetAlpha", "", "d", "alpha", m_alpha}, {"SetExtents", "iiiiu", "b", "x y width height coord_type done", m_no},
        {"SetPosition", "iiu", "b", "x y coord_type done", m_no}, {"SetSize", "ii", "b", "width height done", m_no},
        {"ScrollTo", "u", "b", "type done", m_scroll}, {"ScrollToPoint", "uii", "b", "coord_type x y done", m_scroll}, {0}},
    (const Prop[]){{"version", "u", p_one}, {0}}, NULL};

// ── Action ──────────────────────────────────────────────────────
static const char *action_name(void) { return target.n->role->does & CHECKS ? "toggle" : "click"; }
static void p_actions(Call *c) { msg_put(c->out, "i", 1); }
static void m_action_name(Call *c) {
    i32 i;
    if (rd_get(&c->in, "i", &i)) msg_put(c->out, "s", i ? "" : action_name());
}
static void m_action_text(Call *c) { msg_put(c->out, "s", ""); }
static void m_actions(Call *c) {
    msg_open_array(c->out, "(sss)");
    msg_put(c->out, "(sss)", action_name(), "", "");
    msg_close(c->out);
}
static void m_do(Call *c) {
    i32 i;
    if (rd_get(&c->in, "i", &i)) act(c, !i && sensitive(), A11Y_CLICK, 0, 0, 0);
}
static const Iface action = {A_("Action"),
    (const Method[]){{"GetDescription", "i", "s", "index description", m_action_text}, {"GetName", "i", "s", "index name", m_action_name},
        {"GetLocalizedName", "i", "s", "index name", m_action_name}, {"GetKeyBinding", "i", "s", "index keys", m_action_text},
        {"GetActions", "", "a(sss)", "actions", m_actions}, {"DoAction", "i", "b", "index done", m_do}, {0}},
    (const Prop[]){{"version", "u", p_one}, {"NActions", "i", p_actions}, {0}}, NULL};

// ── Value ───────────────────────────────────────────────────────
static void p_lo(Call *c) { msg_put(c->out, "d", target.n->lo); }
static void p_hi(Call *c) { msg_put(c->out, "d", target.n->hi); }
static void p_step(Call *c) { msg_put(c->out, "d", 0.0); }
static void p_number(Call *c) { msg_put(c->out, "d", target.n->number); }
static void s_number(Call *c) {
    double v;
    if (!rd_get(&c->in, "d", &v) || !isfinite(v) || !(target.n->role->does & CAN_FOCUS) ||
        !sensitive()) { call_fail(c, "InvalidArgs", "It cannot have this value"); return; }
    if (A.act) A.act(target.w->key, target.n->id, A11Y_SET, CLAMP(v, target.n->lo, target.n->hi), 0, 0, A.user);
}
static const Iface value = {A_("Value"), (const Method[]){{0}},
    (const Prop[]){{"version", "u", p_one}, {"MinimumValue", "d", p_lo}, {"MaximumValue", "d", p_hi}, {"MinimumIncrement", "d", p_step},
        {"CurrentValue", "d", p_number, s_number}, {"Text", "s", p_description}, {0}}, NULL};

// ── Text ────────────────────────────────────────────────────────
static int byte_at(const char *s, int character) { // where the nth character starts; the end if there are fewer
    int i = 0;
    for (; character > 0 && s[i]; character--) do i++; while (((u8)s[i] & 0xC0) == 0x80);
    return i;
}
typedef enum { UNIT_CHAR, UNIT_WORD, UNIT_SENTENCE, UNIT_LINE, UNIT_PARAGRAPH } Unit;
static bool starts_unit(const char *s, int i, Unit u) {
    if (u == UNIT_CHAR || i == 0) return true;
    int before = utf8_prev(s, i);
    if (u >= UNIT_LINE) return s[before] == '\n'; // how the lines were broken on the screen is not known here
    const char *a = s + before, *b = s + i, *end = b + strlen(b);
    u32 p = utf8_next(&a, end), n = utf8_next(&b, end);
    if (u == UNIT_WORD) return cp_is_word(n) && !cp_is_word(p);
    if (!cp_is_space(p) || cp_is_space(n)) return p == '\n';
    int k = before;
    while (k > 0 && cp_is_space((u8)s[k])) k = utf8_prev(s, k);
    return s[k] == '.' || s[k] == '!' || s[k] == '?';
}
static void unit_around(const char *s, int at, Unit u, int *from, int *to) {
    int len = (int)strlen(s);
    if (at >= len && u != UNIT_LINE && u != UNIT_PARAGRAPH) { *from = *to = len; return; }
    for (*from = MIN(at, len); *from > 0 && !starts_unit(s, *from, u);) *from = utf8_prev(s, *from);
    for (*to = utf8_after(s, len, MIN(at, len)); *to < len && !starts_unit(s, *to, u);) *to = utf8_after(s, len, *to);
}
static void put_part(Msg *m, const char *s, int from, int to) {
    char *part = xstrndup(s + from, (size_t)MAX(to - from, 0));
    msg_put(m, "sii", part, chars(s, from), chars(s, to));
    free(part);
}
static void p_length(Call *c) { msg_put(c->out, "i", chars(target.n->text, INT32_MAX)); }
static void p_caret(Call *c) { msg_put(c->out, "i", chars(target.n->text, target.n->caret)); }
static void m_string_at(Call *c) {
    i32 at;
    u32 unit;
    int from, to;
    const char *s = target.n->text;
    if (!rd_get(&c->in, "iu", &at, &unit)) return;
    unit_around(s, byte_at(s, at), (Unit)MIN(unit, UNIT_PARAGRAPH), &from, &to);
    put_part(c->out, s, from, to);
}
static void m_text(Call *c) {
    i32 from, to;
    const char *s = target.n->text;
    if (!rd_get(&c->in, "ii", &from, &to)) return;
    int a = byte_at(s, from), b = to < 0 ? (int)strlen(s) : byte_at(s, to);
    char *part = xstrndup(s + a, (size_t)MAX(b - a, 0));
    msg_put(c->out, "s", part);
    free(part);
}
static void old_text(Call *c, int where) { // the older calls, with start and end kinds of each unit
    static const Unit unit[] = {UNIT_CHAR, UNIT_WORD, UNIT_WORD, UNIT_SENTENCE, UNIT_SENTENCE, UNIT_LINE, UNIT_LINE};
    i32 at;
    u32 type;
    int from, to;
    const char *s = target.n->text;
    if (!rd_get(&c->in, "iu", &at, &type)) return;
    Unit u = unit[MIN(type, 6)];
    unit_around(s, byte_at(s, at), u, &from, &to);
    if (where < 0) {
        if (from) unit_around(s, utf8_prev(s, from), u, &from, &to);
        else to = 0;
    } else if (where > 0) unit_around(s, to, u, &from, &to);
    put_part(c->out, s, from, to);
}
static void m_text_before(Call *c) { old_text(c, -1); }
static void m_text_at(Call *c) { old_text(c, 0); }
static void m_text_after(Call *c) { old_text(c, 1); }
static void m_character(Call *c) {
    i32 at;
    if (!rd_get(&c->in, "i", &at)) return;
    const char *s = target.n->text + byte_at(target.n->text, at);
    msg_put(c->out, "i", (int)utf8_next(&s, s + strlen(s)));
}
static void m_attribute(Call *c) { msg_put(c->out, "s", ""); }
static void m_run(Call *c) { msg_put(c->out, "a{ss}ii", 0, chars(target.n->text, INT32_MAX)); }
static void m_defaults(Call *c) { msg_put(c->out, "a{ss}"); }
static void m_text_rect(Call *c) { put_rect(c->out, extents(0)); } // of the whole text: the closest we know
static void m_offset_at(Call *c) { msg_put(c->out, "i", -1); }
static void m_selections(Call *c) { msg_put(c->out, "i", target.n->from < target.n->to); }
static void m_selection(Call *c) { msg_put(c->out, "ii", chars(target.n->text, target.n->from), chars(target.n->text, target.n->to)); }
static void select_range(Call *c, i32 from, i32 to) {
    const char *s = target.n->text;
    int k = target.n->role->does & SECRET ? 3 : 1, end = (int)strlen(s);
    act(c, target.n->role->does & EDITS && sensitive(), A11Y_SELECT, 0, (from < 0 ? end : byte_at(s, from)) / k, (to < 0 ? end : byte_at(s, to)) / k);
}
static void m_set_caret(Call *c) {
    i32 at;
    if (rd_get(&c->in, "i", &at)) select_range(c, at, at);
}
static void m_add_selection(Call *c) {
    i32 from, to;
    if (rd_get(&c->in, "ii", &from, &to)) select_range(c, from, to);
}
static void m_set_selection(Call *c) {
    i32 which, from, to;
    if (rd_get(&c->in, "iii", &which, &from, &to)) select_range(c, from, to);
}
static void m_remove_selection(Call *c) {
    int at = chars(target.n->text, target.n->caret);
    select_range(c, at, at);
}
static void m_ranges(Call *c) { msg_put(c->out, "a(iisv)"); }
static const Iface text = {A_("Text"),
    (const Method[]){{"GetStringAtOffset", "iu", "sii", "offset granularity text start end", m_string_at}, {"GetText", "ii", "s", "start end text", m_text},
        {"SetCaretOffset", "i", "b", "offset done", m_set_caret}, {"GetTextBeforeOffset", "iu", "sii", "offset type text start end", m_text_before},
        {"GetTextAtOffset", "iu", "sii", "offset type text start end", m_text_at},
        {"GetTextAfterOffset", "iu", "sii", "offset type text start end", m_text_after},
        {"GetCharacterAtOffset", "i", "i", "offset character", m_character}, {"GetAttributeValue", "is", "s", "offset name value", m_attribute},
        {"GetAttributes", "i", "a{ss}ii", "offset attributes start end", m_run}, {"GetDefaultAttributes", "", "a{ss}", "attributes", m_defaults},
        {"GetCharacterExtents", "iu", "iiii", "offset coord_type x y width height", m_text_rect},
        {"GetOffsetAtPoint", "iiu", "i", "x y coord_type offset", m_offset_at},
        {"GetNSelections", "", "i", "count", m_selections}, {"GetSelection", "i", "ii", "which start end", m_selection},
        {"AddSelection", "ii", "b", "start end done", m_add_selection}, {"RemoveSelection", "i", "b", "which done", m_remove_selection},
        {"SetSelection", "iii", "b", "which start end done", m_set_selection},
        {"GetRangeExtents", "iiu", "iiii", "start end coord_type x y width height", m_text_rect},
        {"GetBoundedRanges", "iiiiuuu", "a(iisv)", "x y width height coord_type x_clip y_clip ranges", m_ranges},
        {"GetAttributeRun", "ib", "a{ss}ii", "offset defaults attributes start end", m_run}, {"GetDefaultAttributeSet", "", "a{ss}", "attributes", m_defaults},
        {"ScrollSubstringTo", "iiu", "b", "start end type done", m_scroll},
        {"ScrollSubstringToPoint", "iiuii", "b", "start end coord_type x y done", m_scroll}, {0}},
    (const Prop[]){{"version", "u", p_one}, {"CharacterCount", "i", p_length}, {"CaretOffset", "i", p_caret}, {0}}, NULL};

// ── Finding objects ─────────────────────────────────────────────
static const Iface *const *ifaces_here(void) {
    static const Iface *list[6];
    int n = 0;
    list[n++] = &accessible;
    list[n++] = target.w ? &component : &application;
    if (target.n && target.n->role->does & CAN_CLICK) list[n++] = &action;
    if (target.n && target.n->text) list[n++] = &text;
    if (target.n && target.n->lo < target.n->hi) list[n++] = &value;
    list[n] = NULL;
    return list;
}
static const Iface *const *resolve(const char *path, void **user) {
    (void)user;
    target = (struct Target){0};
    if (!strcmp(path, ROOT)) return ifaces_here();
    const char *s = path + strlen(BASE);
    if (*s != 'w') return NULL;
    char *end;
    int no = (int)strtol(s + 1, &end, 10);
    for (int i = 0; i < A.wins.n; i++) if (A.wins.v[i]->no == no && A.wins.v[i]->told) target.w = A.wins.v[i];
    if (!target.w || (*end && *end != '_')) return NULL;
    if (!*end) return ifaces_here();
    target.n = node_by_id(&target.w->now, strtoull(end + 1, &end, 16));
    return target.n && !*end ? ifaces_here() : NULL;
}
// Readers may fetch everything at once here; answered empty, they ask for each object as they come to it
static void m_items(Call *c) { msg_put(c->out, "a((so)(so)(so)iiassusau)"); }
static const Iface cache = {A_("Cache"), (const Method[]){{"GetItems", "", "a((so)(so)(so)iiassusau)", "nodes", m_items}, {0}},
    (const Prop[]){{"version", "u", p_one}, {0}},
    (const SignalInfo[]){{"AddAccessible", "((so)(so)(so)iiassusau)", "nodeAdded"}, {"RemoveAccessible", "(so)", "nodeRemoved"}, {0}}};

// ── Coming and going ────────────────────────────────────────────
static void ask_status(Bus *b);

static void turn_off(void) {
    A.on = false;
    loop_cancel(A.flush);
    A.flush = 0;
    for (int i = 0; i < A.wins.n; i++) {
        frame_free(&A.wins.v[i]->now);
        frame_free(&A.wins.v[i]->next);
        free(A.wins.v[i]);
    }
    vec_free(&A.wins);
    free(A.parent_name);
    free(A.parent_path);
    A.parent_name = A.parent_path = NULL;
    target = (struct Target){0};
    Bus *b = A.bus;
    A.bus = NULL;
    bus_close(b);
}
static void embedded(Bus *b, const Msg *r, void *user) {
    (void)user;
    Rd rd = msg_read(r), pair;
    const char *name, *path;
    if (b != A.bus || r->type != MSG_RETURN || !rd_into(&rd, &pair) || !rd_get(&pair, "so", &name, &path)) {
        log_msg("a11y: not registered: %s", r->error ? r->error : "bad answer");
        return;
    }
    free(A.parent_name);
    free(A.parent_path);
    A.parent_name = xstrdup(name);
    A.parent_path = xstrdup(path);
    A.on = true;
    for (int i = 0; i < A.wins.n; i++) A.wins.v[i]->told = false; // a new registry has heard nothing
    log_msg("a11y: a screen reader may listen");
    if (A.wake) A.wake(A.user);
}
static void try_again(void *user) {
    (void)user;
    A.retry = 0;
    if (!A.bus && bus_owner(bus_session(), LAUNCHER)) ask_status(bus_session());
}
static void on_registry(Bus *b, const char *owner, void *user) {
    (void)user;
    if (b != A.bus) return;
    if (owner) {
        Msg *m = msg_call(REGISTRY, ROOT, A_("Socket"), "Embed");
        msg_put(m, "(so)", bus_name(b), ROOT);
        bus_call(b, m, 25, embedded, NULL);
    } else if (!bus_alive(b)) { // the whole accessibility bus is gone; another may come
        turn_off();
        if (!A.retry) A.retry = loop_timer(2, try_again, NULL);
    } else A.on = false;
}
static void got_address(Bus *b, const Msg *r, void *user) {
    (void)b; (void)user;
    static const Iface *const caches[] = {&cache, NULL};
    Rd rd = msg_read(r);
    const char *address;
    if (A.bus || r->type != MSG_RETURN || !rd_get(&rd, "s", &address) || !(A.bus = bus_open(address, false))) return;
    bus_export_tree(A.bus, "/org/a11y/atspi/accessible", resolve, NULL);
    bus_export(A.bus, "/org/a11y/atspi/cache", caches, NULL);
    // Its bus starts the registry when it is called, but not when it is watched
    Msg *m = msg_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "StartServiceByName");
    msg_put(m, "su", REGISTRY, 0u);
    bus_send(A.bus, m);
    bus_watch_name(A.bus, REGISTRY, on_registry, NULL);
}
static void wanted(bool yes) {
    if (yes && !A.bus) bus_call(bus_session(), msg_call(LAUNCHER, LAUNCHER_PATH, LAUNCHER, "GetAddress"), 25, got_address, NULL);
}
static void got_status(Bus *b, const Msg *r, void *user) {
    (void)b; (void)user;
    Rd rd = msg_read(r), v;
    bool on = false;
    if (r->type == MSG_RETURN && rd_into(&rd, &v) && rd_get(&v, "b", &on)) wanted(on);
}
static void ask_status(Bus *b) {
    static const char *const names[] = {"IsEnabled", "ScreenReaderEnabled"};
    for (int i = 0; i < COUNT(names); i++) {
        Msg *m = msg_call(LAUNCHER, LAUNCHER_PATH, "org.freedesktop.DBus.Properties", "Get");
        m->flags |= MSG_NO_AUTOSTART; // nobody needs it if nobody started it
        msg_put(m, "ss", "org.a11y.Status", names[i]);
        bus_call(b, m, 25, got_status, NULL);
    }
}
static void on_status(Bus *b, const Msg *m, void *user) {
    (void)user;
    Rd r = msg_read(m), props, v;
    const char *iface;
    bool on = false, any = false;
    if (!rd_get(&r, "s", &iface) || strcmp(iface, "org.a11y.Status") || !rd_into(&r, &props)) return;
    if (rd_find(props, "IsEnabled", &v) && rd_get(&v, "b", &on)) any |= on;
    if (rd_find(props, "ScreenReaderEnabled", &v) && rd_get(&v, "b", &on)) any |= on;
    if (any) wanted(true);
    else if (A.bus) { turn_off(); ask_status(b); } // one of the two went off; the other may still be on
}
static void on_launcher(Bus *b, const char *owner, void *user) {
    (void)user;
    if (owner) ask_status(b);
    else if (A.bus) turn_off();
}
void a11y_start(void (*wake)(void *), A11yAct fn, void *user) {
    Bus *b = bus_session();
    A.wake = wake;
    A.act = fn;
    A.user = user;
    if (!b || A.started) return;
    A.started = true;
    bus_match(b, LAUNCHER, LAUNCHER_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged", on_status, NULL);
    bus_watch_name(b, LAUNCHER, on_launcher, NULL);
}
bool a11y_active(void) { return A.on; }

void a11y_frame(void *key, const char *title, float w, float h, bool active, const A11yNode *nodes, int n, u64 focus) {
    if (!A.on) return;
    Win *win = NULL;
    for (int i = 0; i < A.wins.n; i++) if (A.wins.v[i]->key == key) win = A.wins.v[i];
    if (!win) {
        if (A.wins.n >= MAX_WINDOWS) return;
        win = xcalloc(1, sizeof *win);
        win->key = key;
        win->no = ++A.next_no;
        vec_push(&A.wins, win);
    }
    frame_fill(&win->next, title, w, h, active, nodes, n, focus);
    win->waiting = true;
    double wait = win->at + interval - now_s();
    if (wait <= 0 || in_a_hurry(win)) publish(win);
    else if (!A.flush) A.flush = loop_timer(wait, flush, NULL);
}
void a11y_gone(void *key) {
    for (int i = 0; i < A.wins.n; i++) {
        Win *w = A.wins.v[i];
        if (w->key != key) continue;
        if (A.on && w->told) {
            window_event(w, "Destroy");
            child_event(w, &w->now, NULL, false);
        }
        vec_del(&A.wins, i);
        frame_free(&w->now);
        frame_free(&w->next);
        free(w);
        return;
    }
}
void a11y_say(const char *s, bool urgent) {
    if (!A.on || !s || !*s) return;
    const Win *w = A.wins.n ? A.wins.v[0] : NULL;
    for (int i = 0; i < A.wins.n; i++) if (A.wins.v[i]->now.active) w = A.wins.v[i];
    Msg *m = event(w, NULL, OBJECT_, "Announcement", "", urgent ? 2 : 1, 0);
    msg_put(m, "v", "s", s);
    finish(m);
}
void a11y_end(void) {
    loop_cancel(A.retry);
    turn_off();
    memset(&A, 0, sizeof A);
}
