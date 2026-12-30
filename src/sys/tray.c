// The tray: org.kde.StatusNotifierItem for the icon, com.canonical.dbusmenu for its menu.
#include "sys/parts.h"
#include "sys/sys.h"
#include <unistd.h>

#define WATCHER "org.kde.StatusNotifierWatcher"
#define ITEM "org.kde.StatusNotifierItem"
#define ITEM_PATH "/StatusNotifierItem"
#define MENU "com.canonical.dbusmenu"
#define MENU_PATH "/MenuBar"

static const int sizes[] = {16, 22, 24, 32, 48, 64};
enum { OWN_ID = 1 << 30 }; // menu ids from here on are ours: separators, and ids the app used twice

typedef struct { int size; u8 *px; } Pixmap;
typedef struct { char *label; int id, menu_id; bool separator, disabled, checked; } Entry;

static struct {
    bool started, shown, attention;
    char name[64], *tooltip, *token;
    u64 icon_hash;
    Vec(Pixmap) icon;
    Vec(Entry) menu;
    u32 revision;
    void (*fn)(int, void *);
    void (*activate)(const char *, void *);
    void *user;
} T;

// ── Pixels ──────────────────────────────────────────────────────
void image_bytes(const Image *im, PixelOrder order, u8 *out) {
    for (size_t i = 0, n = (size_t)im->w * (size_t)im->h; i < n; i++, out += 4) {
        u32 p = im->px[i], a = im->opaque ? 255 : p >> 24;
        u8 c[3];
        for (int k = 0; k < 3; k++) c[k] = (u8)(a ? MIN(((p >> (16 - 8 * k) & 255) * 255 + a / 2) / a, 255) : 0);
        int at = order == PX_ARGB;
        out[at ? 0 : 3] = (u8)a;
        memcpy(out + at, c, 3);
    }
}
Image *image_fit(const Image *im, int size) {
    if (size <= 0 || im->w <= 0 || im->h <= 0 || !im->px) return NULL;
    int big = MAX(im->w, im->h), w = MAX(1, (int)((i64)im->w * size / big)), h = MAX(1, (int)((i64)im->h * size / big));
    Image *small = image_scale(im, w, h), *o = small ? image_new(size, size) : NULL;
    if (o) {
        o->opaque = im->opaque && w == h;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                o->px[(y + (size - h) / 2) * size + x + (size - w) / 2] = small->px[y * w + x] | (im->opaque ? 0xFF000000u : 0);
    }
    image_free(small);
    return o;
}
static void free_icon(void) {
    for (int i = 0; i < T.icon.n; i++) free(T.icon.v[i].px);
    T.icon.n = 0;
}
static bool set_icon(const Image *im) {
    u64 h = im && im->px ? hash_bytes(im->px, (size_t)im->w * (size_t)im->h * 4, (u64)im->w) : 0;
    if (h == T.icon_hash) return false;
    T.icon_hash = h;
    free_icon();
    for (int i = 0; h && i < COUNT(sizes); i++) {
        if (i && sizes[i] > MAX(im->w, im->h)) break; // the host scales up as well as we do
        Image *s = image_fit(im, sizes[i]);
        if (!s) break;
        Pixmap p = {sizes[i], xmalloc((size_t)sizes[i] * (size_t)sizes[i] * 4)};
        image_bytes(s, PX_ARGB, p.px);
        image_free(s);
        vec_push(&T.icon, p);
    }
    return true;
}

// ── The item ────────────────────────────────────────────────────
static void put_pixmaps(Msg *m, bool any) {
    msg_open_array(m, "(iiay)");
    for (int i = 0; any && i < T.icon.n; i++) {
        int s = T.icon.v[i].size;
        msg_open_struct(m, NULL);
        msg_put(m, "iiay", s, s, T.icon.v[i].px, (size_t)s * (size_t)s * 4);
        msg_close(m);
    }
    msg_close(m);
}
static const char *tooltip(void) { return T.tooltip && *T.tooltip ? T.tooltip : APP_NAME; }
static void p_category(Call *c) { msg_put(c->out, "s", "Communications"); }
static void p_id(Call *c) { msg_put(c->out, "s", APP_ID); }
static void p_title(Call *c) { msg_put(c->out, "s", APP_NAME); }
static void p_status(Call *c) { msg_put(c->out, "s", T.attention ? "NeedsAttention" : "Active"); }
static void p_window(Call *c) { msg_put(c->out, "i", 0); }
static void p_empty(Call *c) { msg_put(c->out, "s", ""); }
static void p_pixmap(Call *c) { put_pixmaps(c->out, true); }
static void p_no_pixmap(Call *c) { put_pixmaps(c->out, false); }
static void p_is_menu(Call *c) { msg_put(c->out, "b", 0); }
static void p_menu(Call *c) { msg_put(c->out, "o", MENU_PATH); }
static void p_tooltip(Call *c) {
    msg_open_struct(c->out, NULL);
    msg_put(c->out, "s", "");
    put_pixmaps(c->out, false);
    msg_put(c->out, "ss", tooltip(), "");
    msg_close(c->out);
}
static void m_activate(Call *c) {
    (void)c;
    char *token = T.token;
    T.token = NULL;
    if (T.activate) T.activate(token, T.user);
    free(token);
}
static void m_nothing(Call *c) { (void)c; }
static void m_token(Call *c) {
    const char *s;
    if (!rd_get(&c->in, "s", &s)) return;
    free(T.token);
    T.token = *s ? xstrdup(s) : NULL;
}
static const Iface item_iface = {ITEM,
    (const Method[]){{"Activate", "ii", "", "x y", m_activate}, {"SecondaryActivate", "ii", "", "x y", m_activate},
        {"ContextMenu", "ii", "", "x y", m_nothing}, {"Scroll", "is", "", "delta orientation", m_nothing},
        {"ProvideXdgActivationToken", "s", "", "token", m_token}, {0}},
    (const Prop[]){{"Category", "s", p_category}, {"Id", "s", p_id}, {"Title", "s", p_title}, {"Status", "s", p_status},
        {"WindowId", "i", p_window}, {"IconName", "s", p_empty}, {"IconPixmap", "a(iiay)", p_pixmap}, {"IconThemePath", "s", p_empty},
        {"OverlayIconName", "s", p_empty}, {"OverlayIconPixmap", "a(iiay)", p_no_pixmap}, {"AttentionIconName", "s", p_empty},
        {"AttentionIconPixmap", "a(iiay)", p_pixmap}, {"AttentionMovieName", "s", p_empty}, {"ToolTip", "(sa(iiay)ss)", p_tooltip},
        {"ItemIsMenu", "b", p_is_menu}, {"Menu", "o", p_menu}, {0}},
    (const SignalInfo[]){{"NewTitle", ""}, {"NewIcon", ""}, {"NewAttentionIcon", ""}, {"NewOverlayIcon", ""}, {"NewToolTip", ""},
        {"NewStatus", "s", "status"}, {0}}};

// ── The menu ────────────────────────────────────────────────────
static const Entry *entry(int menu_id) {
    for (int i = 0; i < T.menu.n; i++) if (T.menu.v[i].menu_id == menu_id) return &T.menu.v[i];
    return NULL;
}
static bool asked_for(Rd names, const char *name) {
    if (!rd_more(&names)) return true; // no names: all
    for (const char *s; rd_more(&names) && rd_get(&names, "s", &s);) if (!strcmp(s, name)) return true;
    return false;
}
static bool open_prop(Msg *m, Rd names, const char *name) {
    if (!asked_for(names, name)) return false;
    msg_open_struct(m, NULL);
    msg_put(m, "s", name);
    return true;
}
// a{sv}, only what differs from the defaults; e NULL: the root
static void put_props(Msg *m, const Entry *e, Rd names) {
    msg_open_array(m, "{sv}");
    if (!e) {
        if (open_prop(m, names, "children-display")) msg_put(m, "v", "s", "submenu"), msg_close(m);
    } else if (e->separator) {
        if (open_prop(m, names, "type")) msg_put(m, "v", "s", "separator"), msg_close(m);
    } else {
        if (open_prop(m, names, "label")) msg_put(m, "v", "s", e->label), msg_close(m);
        if (e->disabled && open_prop(m, names, "enabled")) msg_put(m, "v", "b", 0), msg_close(m);
        if (e->checked && open_prop(m, names, "toggle-type")) msg_put(m, "v", "s", "checkmark"), msg_close(m);
        if (e->checked && open_prop(m, names, "toggle-state")) msg_put(m, "v", "i", 1), msg_close(m);
    }
    msg_close(m);
}
static void m_layout(Call *c) {
    i32 parent, depth;
    Rd names;
    if (!rd_get(&c->in, "ii", &parent, &depth) || !rd_into(&c->in, &names)) return;
    const Entry *e = parent ? entry(parent) : NULL;
    if (parent && !e) { call_fail(c, "InvalidArgs", "No such menu item"); return; }
    msg_put(c->out, "u", T.revision);
    msg_open_struct(c->out, "(ia{sv}av)");
    msg_put(c->out, "i", parent);
    put_props(c->out, e, names);
    msg_open_array(c->out, "v");
    for (int i = 0; !parent && depth && i < T.menu.n; i++) {
        msg_open_variant(c->out, "(ia{sv}av)");
        msg_open_struct(c->out, NULL);
        msg_put(c->out, "i", T.menu.v[i].menu_id);
        put_props(c->out, &T.menu.v[i], names);
        msg_put(c->out, "av");
        msg_close(c->out);
        msg_close(c->out);
    }
    msg_close(c->out);
    msg_close(c->out);
}
static void m_group(Call *c) {
    Rd ids, names;
    if (!rd_into(&c->in, &ids) || !rd_into(&c->in, &names)) return;
    msg_open_array(c->out, "(ia{sv})");
    bool all = !rd_more(&ids);
    for (int i = -1; all && i < T.menu.n; i++) {
        msg_open_struct(c->out, NULL);
        msg_put(c->out, "i", i < 0 ? 0 : T.menu.v[i].menu_id);
        put_props(c->out, i < 0 ? NULL : &T.menu.v[i], names);
        msg_close(c->out);
    }
    for (i32 id; !all && rd_more(&ids) && rd_get(&ids, "i", &id);) {
        const Entry *e = entry(id);
        if (id && !e) continue;
        msg_open_struct(c->out, NULL);
        msg_put(c->out, "i", id);
        put_props(c->out, e, names);
        msg_close(c->out);
    }
    msg_close(c->out);
}
static void m_property(Call *c) {
    i32 id;
    const char *name;
    if (!rd_get(&c->in, "is", &id, &name)) return;
    const Entry *e = id ? entry(id) : NULL;
    if (id && !e) call_fail(c, "InvalidArgs", "No such menu item");
    else if (!id && !strcmp(name, "children-display")) msg_put(c->out, "v", "s", "submenu");
    else if (e && !strcmp(name, "label")) msg_put(c->out, "v", "s", e->label);
    else if (e && !strcmp(name, "type")) msg_put(c->out, "v", "s", e->separator ? "separator" : "standard");
    else if (!strcmp(name, "enabled")) msg_put(c->out, "v", "b", !e || !e->disabled);
    else if (!strcmp(name, "visible")) msg_put(c->out, "v", "b", 1);
    else if (e && !strcmp(name, "toggle-type")) msg_put(c->out, "v", "s", e->checked ? "checkmark" : "");
    else if (e && !strcmp(name, "toggle-state")) msg_put(c->out, "v", "i", e->checked ? 1 : -1);
    else call_fail(c, "InvalidArgs", "No such property");
}
static void event(i32 id, const char *what) {
    // By id, not by place: the menu may have changed while it was open
    const Entry *e = entry(id);
    if (strcmp(what, "clicked") || !e || e->separator || e->disabled || !T.fn) return;
    T.fn(e->id, T.user);
}
static void m_event(Call *c) {
    i32 id;
    const char *what;
    if (rd_get(&c->in, "is", &id, &what)) event(id, what);
}
static void m_events(Call *c) {
    Rd list, e;
    msg_open_array(c->out, "i");
    if (rd_into(&c->in, &list))
        while (rd_more(&list) && rd_into(&list, &e)) {
            i32 id;
            const char *what;
            if (!rd_get(&e, "is", &id, &what)) break;
            if (id && !entry(id)) msg_put(c->out, "i", id);
            else event(id, what);
        }
    msg_close(c->out);
}
static void m_about(Call *c) { msg_put(c->out, "b", 0); }
static void m_abouts(Call *c) { msg_put(c->out, "aiai"); }
static void p_version(Call *c) { msg_put(c->out, "u", 3u); }
static void p_direction(Call *c) { msg_put(c->out, "s", "ltr"); }
static void p_menu_status(Call *c) { msg_put(c->out, "s", "normal"); }
static void p_paths(Call *c) { msg_put(c->out, "as", NULL); }
static const Iface menu_iface = {MENU,
    (const Method[]){{"GetLayout", "iias", "u(ia{sv}av)", "parentId recursionDepth propertyNames revision layout", m_layout},
        {"GetGroupProperties", "aias", "a(ia{sv})", "ids propertyNames properties", m_group},
        {"GetProperty", "is", "v", "id name value", m_property}, {"Event", "isvu", "", "id eventId data timestamp", m_event},
        {"EventGroup", "a(isvu)", "ai", "events idErrors", m_events}, {"AboutToShow", "i", "b", "id needUpdate", m_about},
        {"AboutToShowGroup", "ai", "aiai", "ids updatesNeeded idErrors", m_abouts}, {0}},
    (const Prop[]){{"Version", "u", p_version}, {"TextDirection", "s", p_direction}, {"Status", "s", p_menu_status},
        {"IconThemePath", "as", p_paths}, {0}},
    (const SignalInfo[]){{"ItemsPropertiesUpdated", "a(ia{sv})a(ias)", "updatedProps removedProps"},
        {"LayoutUpdated", "ui", "revision parent"}, {"ItemActivationRequested", "iu", "id timestamp"}, {0}}};

// ── Showing it ──────────────────────────────────────────────────
static void changed(const char *member) { bus_send(bus_session(), msg_signal(ITEM_PATH, ITEM, member)); }
static void enlist(Bus *b) {
    if (!T.shown || !bus_owner(b, WATCHER)) return;
    Msg *m = msg_call(WATCHER, "/StatusNotifierWatcher", WATCHER, "RegisterStatusNotifierItem");
    msg_put(m, "s", T.name);
    bus_send(b, m);
}
static void on_watcher(Bus *b, const char *owner, void *user) {
    (void)user;
    if (owner) enlist(b); // a new bar, or the old one restarted
}
void tray_show(const Image *icon, const char *text, bool attention) {
    Bus *b = bus_session();
    if (!b) return;
    bool new_icon = set_icon(icon), new_text = !str_eq(text, T.tooltip), new_state = attention != T.attention;
    if (new_text) {
        free(T.tooltip);
        T.tooltip = xstrdup(text);
    }
    T.attention = attention;
    if (T.shown) {
        if (new_icon) changed("NewIcon"), changed("NewAttentionIcon");
        if (new_text) changed("NewToolTip");
        if (new_state) {
            Msg *m = msg_signal(ITEM_PATH, ITEM, "NewStatus");
            msg_put(m, "s", attention ? "NeedsAttention" : "Active");
            bus_send(b, m);
        }
        return;
    }
    T.shown = true;
    static const Iface *const item[] = {&item_iface, NULL}, *const menu[] = {&menu_iface, NULL};
    snprintf(T.name, sizeof T.name, ITEM "-%d-1", (int)getpid());
    bus_export(b, ITEM_PATH, item, NULL);
    bus_export(b, MENU_PATH, menu, NULL);
    bus_own(b, T.name);
    if (T.started) { enlist(b); return; }
    T.started = true;
    bus_watch_name(b, WATCHER, on_watcher, NULL);
}
static char *menu_label(const char *s) { // "_" would mark an access key
    Buf b = {0};
    buf_str(&b, "");
    for (s = s ? s : ""; *s; s++) { if (*s == '_') buf_ch(&b, '_'); buf_ch(&b, *s); }
    return b.p;
}
static void free_menu(void) {
    for (int i = 0; i < T.menu.n; i++) free(T.menu.v[i].label);
    T.menu.n = 0;
}
void tray_menu(const TrayItem *items, int n, void (*fn)(int, void *), void (*activate)(const char *, void *), void *user) {
    T.fn = fn;
    T.activate = activate;
    T.user = user;
    bool same = n == T.menu.n;
    Vec(Entry) old = {T.menu.v, T.menu.n, T.menu.cap};
    memset(&T.menu, 0, sizeof T.menu);
    for (int i = 0; i < n; i++) {
        const TrayItem *t = &items[i];
        bool own = t->separator || t->id <= 0 || t->id >= OWN_ID || entry(t->id);
        Entry e = {menu_label(t->label), t->id, own ? OWN_ID + i : t->id, t->separator, t->disabled, t->checked};
        vec_push(&T.menu, e);
        const Entry *o = same ? &old.v[i] : NULL;
        same = o && o->menu_id == e.menu_id && o->id == e.id && !strcmp(o->label, e.label) && o->separator == e.separator &&
               o->disabled == e.disabled && o->checked == e.checked;
    }
    for (int i = 0; i < old.n; i++) free(old.v[i].label);
    vec_free(&old);
    if (same) return;
    T.revision++;
    if (!T.shown) return;
    Msg *m = msg_signal(MENU_PATH, MENU, "LayoutUpdated");
    msg_put(m, "ui", T.revision, 0);
    bus_send(bus_session(), m);
}
void tray_hide(void) {
    Bus *b = bus_session();
    if (!T.shown) return;
    T.shown = false;
    bus_disown(b, T.name); // the watcher sees the name go
    bus_export(b, ITEM_PATH, NULL, NULL);
    bus_export(b, MENU_PATH, NULL, NULL);
}
bool tray_visible(void) { return T.shown && bus_owner(bus_session(), WATCHER); }
void tray_end(void) {
    tray_hide();
    free_icon();
    free_menu();
    vec_free(&T.icon);
    vec_free(&T.menu);
    free(T.tooltip);
    free(T.token);
    memset(&T, 0, sizeof T);
}
