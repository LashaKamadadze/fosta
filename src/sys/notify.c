// Notifications: org.freedesktop.Notifications.
#include "sys/parts.h"
#include "sys/sys.h"

#define SERVICE "org.freedesktop.Notifications"
#define OBJECT "/org/freedesktop/Notifications"

enum { MAX_LIVE = 200, MAX_TITLE = 300, MAX_BODY = 2000, MAX_ICON = 192 };

typedef struct {
    int id;            // ours; the server's comes later
    u32 server;
    bool flying;       // sent, no answer yet
    bool closing;      // to be closed as soon as the answer names it
    bool waiting;      // the texts below are still to be sent
    char *title, *body, *sound, *token;
    char **actions;    // id, label, ..., NULL
    Image *icon;
    bool resident, urgent;
    void (*fn)(const char *, const char *, const char *, void *);
    void (*taken)(void *);
    void *user;
} Live;

static struct {
    Vec(Live) live;
    int next;
    bool started, asked, known;             // about the capabilities
    bool markup, buttons, reply;
} N;

static Live *by_id(int id) {
    for (int i = 0; i < N.live.n; i++) if (N.live.v[i].id == id) return &N.live.v[i];
    return NULL;
}
static Live *by_server(u32 id) {
    for (int i = 0; id && i < N.live.n; i++) if (N.live.v[i].server == id) return &N.live.v[i];
    return NULL;
}
static void free_texts(Live *l) {
    free(l->title); free(l->body); free(l->sound);
    for (char **a = l->actions; a && *a; a++) free(*a);
    free(l->actions);
    image_free(l->icon);
    l->title = l->body = l->sound = NULL;
    l->actions = NULL;
    l->icon = NULL;
    l->waiting = false;
}
static void forget(Live *l) {
    free_texts(l);
    free(l->token);
    vec_del(&N.live, (int)(l - N.live.v));
}

// ── Text ────────────────────────────────────────────────────────
// At most n bytes, whole characters, nothing that is not text
static char *tidy(const char *s, size_t max, bool lines) {
    Buf b = {0};
    buf_str(&b, "");
    for (const char *p = s ? s : "", *end = p + strlen(p); p < end;) {
        u32 c = utf8_next(&p, end);
        if (c == '\t' || (c == '\n' && !lines)) c = ' ';
        if ((c < 32 && c != '\n') || (c >= 127 && c < 160)) continue;
        if ((c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)) continue; // would reorder what surrounds it
        if (b.n + 4 > max) { buf_str(&b, "…"); break; }
        buf_utf8(&b, c);
    }
    return b.p;
}
static char *escape(const char *s) {
    Buf b = {0};
    buf_str(&b, "");
    for (; *s; s++) {
        if (*s == '&') buf_str(&b, "&amp;");
        else if (*s == '<') buf_str(&b, "&lt;");
        else if (*s == '>') buf_str(&b, "&gt;");
        else if (*s == '"') buf_str(&b, "&quot;");
        else buf_ch(&b, *s);
    }
    return b.p;
}

// ── Sending ─────────────────────────────────────────────────────
static void send_waiting(void);

static void close_on_server(u32 server) {
    Msg *m = msg_call(SERVICE, OBJECT, SERVICE, "CloseNotification");
    m->flags |= MSG_NO_AUTOSTART;
    msg_put(m, "u", server);
    bus_send(bus_session(), m);
}
static void sent(Bus *b, const Msg *r, void *user) {
    (void)b;
    Live *l = by_id((int)(intptr_t)user);
    Rd rd = msg_read(r);
    u32 server = 0;
    if (!l) return;
    l->flying = false;
    if (r->type != MSG_RETURN || !rd_get(&rd, "u", &server) || !server) {
        log_msg("notify: %s", r->error ? r->error : "no id");
        if (!l->waiting) forget(l);
        return;
    }
    l->server = server;
    void (*const taken)(void *) = l->waiting ? NULL : l->taken; // waiting: that was the text before this one
    if (taken) l->taken = NULL, taken(l->user), l = by_id((int)(intptr_t)user);
    if (!l) return;
    if (l->closing) { close_on_server(server); forget(l); return; }
    if (l->waiting) send_waiting(); // changed in the meantime
}
static void put_icon(Msg *m, const Image *im) {
    size_t n = (size_t)im->w * (size_t)im->h * 4;
    u8 *px = xmalloc(n);
    image_bytes(im, PX_RGBA, px);
    msg_open_struct(m, NULL);
    msg_put(m, "sv", "image-data", "(iiibiiay)", im->w, im->h, im->w * 4, true, 8, 4, px, n);
    msg_close(m);
    free(px);
}
static void hint(Msg *m, const char *name, const char *sig, const char *text) {
    msg_open_struct(m, NULL);
    msg_put(m, "sv", name, sig, text);
    msg_close(m);
}
static void hint_number(Msg *m, const char *name, const char *sig, int v) {
    msg_open_struct(m, NULL);
    msg_put(m, "sv", name, sig, v);
    msg_close(m);
}
static void send_one(Live *l) {
    Msg *m = msg_call(SERVICE, OBJECT, SERVICE, "Notify");
    char *body = N.markup ? escape(l->body) : xstrdup(l->body);
    msg_put(m, "susss", APP_NAME, l->server, APP_ID, l->title, body);
    free(body);
    msg_open_array(m, "s");
    for (char **a = l->actions; N.buttons && a && *a; a += 2)
        msg_put(m, "ss", N.reply && !strcmp(a[0], "reply") ? "inline-reply" : a[0], a[1]);
    msg_close(m);
    msg_open_array(m, "{sv}");
    hint(m, "desktop-entry", "s", APP_ID);
    hint(m, "category", "s", "email.arrived");
    hint_number(m, "urgency", "y", l->urgent ? 2 : 1);
    if (l->resident) hint_number(m, "resident", "b", 1);
    if (l->sound && *l->sound) hint(m, *l->sound == '/' ? "sound-file" : "sound-name", "s", l->sound);
    else if (l->sound) hint_number(m, "suppress-sound", "b", 1);
    if (l->icon) put_icon(m, l->icon);
    msg_close(m);
    msg_put(m, "i", -1);
    free_texts(l);
    l->flying = true;
    bus_call(bus_session(), m, 25, sent, (void *)(intptr_t)l->id);
}
static void got_capabilities(Bus *b, const Msg *r, void *user) {
    (void)b; (void)user;
    Rd rd = msg_read(r), list;
    N.asked = false;
    N.markup = N.buttons = N.reply = false;
    if (r->type != MSG_RETURN) { // no daemon, so nobody to show them
        log_msg("notify: %s", r->error);
        for (int i = N.live.n - 1; i >= 0; i--) if (N.live.v[i].waiting) forget(&N.live.v[i]);
        return;
    }
    if (rd_into(&rd, &list))
        for (const char *s; rd_more(&list) && rd_get(&list, "s", &s);) {
            if (!strcmp(s, "body-markup")) N.markup = true;
            if (!strcmp(s, "actions")) N.buttons = true;
            if (!strcmp(s, "inline-reply")) N.reply = true;
        }
    N.known = true;
    send_waiting();
}
static void send_waiting(void) {
    if (!N.known) {
        if (N.asked) return;
        N.asked = true;
        bus_call(bus_session(), msg_call(SERVICE, OBJECT, SERVICE, "GetCapabilities"), 25, got_capabilities, NULL);
        return;
    }
    for (int i = 0; i < N.live.n; i++) if (N.live.v[i].waiting && !N.live.v[i].flying) send_one(&N.live.v[i]);
}

// ── What comes back ─────────────────────────────────────────────
static void clicked(Live *l, const char *action, const char *reply) {
    // The callback may post, close or replace: nothing of l is used after it starts
    char *token = l->token;
    l->token = NULL;
    if (l->fn) l->fn(!strcmp(action, "inline-reply") ? "reply" : action, token, reply, l->user);
    free(token);
}
static void on_signal(Bus *b, const Msg *m, void *user) {
    (void)b; (void)user;
    Rd r = msg_read(m);
    u32 id;
    const char *s = NULL;
    if (!rd_get(&r, "u", &id)) return;
    Live *l = by_server(id);
    if (!l) return;
    if (!strcmp(m->member, "NotificationClosed")) {
        // Not while a replacement is on its way: that opens it again
        if (l->flying || l->waiting) l->server = 0;
        else forget(l);
        return;
    }
    if (!rd_get(&r, "s", &s)) return;
    if (!strcmp(m->member, "ActivationToken")) { free(l->token); l->token = xstrdup(s); }
    else if (!strcmp(m->member, "ActionInvoked")) clicked(l, s, NULL);
    else if (!strcmp(m->member, "NotificationReplied")) clicked(l, "reply", s);
}
static void on_daemon(Bus *b, const char *owner, void *user) {
    (void)b; (void)user;
    // A new daemon knows none of the old notifications, and may have other abilities
    N.known = false;
    for (int i = N.live.n - 1; i >= 0; i--) {
        Live *l = &N.live.v[i];
        l->server = 0;
        if (!l->waiting && !l->flying) forget(l);
    }
    log_msg("notify: daemon %s", owner ? owner : "gone");
}

// ── The calls ───────────────────────────────────────────────────
int notify(const Note *n, void (*fn)(const char *, const char *, const char *, void *), void *user) {
    Bus *b = bus_session();
    if (!b) return 0;
    if (!N.started) {
        N.started = true;
        bus_watch_name(b, SERVICE, on_daemon, NULL);
        bus_match(b, SERVICE, OBJECT, SERVICE, NULL, on_signal, NULL);
    }
    Live *l = n->replaces ? by_id(n->replaces) : NULL;
    if (!l) {
        if (N.live.n >= MAX_LIVE) forget(&N.live.v[0]);
        vec_push(&N.live, ((Live){.id = n->replaces > 0 ? n->replaces : ++N.next}));
        l = &N.live.v[N.live.n - 1];
        N.next = MAX(N.next, l->id);
    }
    int id = l->id;
    free_texts(l);
    l->title = tidy(n->title, MAX_TITLE, false);
    l->body = tidy(n->body, MAX_BODY, true);
    l->sound = n->sound ? xstrdup(n->sound) : NULL;
    if (n->icon && n->icon->w > 0) l->icon = image_fit(n->icon, MIN(MAX(n->icon->w, n->icon->h), MAX_ICON));
    Vec(char *) a = {0};
    bool body = false;
    for (const char *const *p = n->actions; p && p[0] && p[1]; p += 2) {
        body |= !strcmp(p[0], "default");
        vec_push(&a, xstrdup(p[0]));
        vec_push(&a, tidy(p[1], 100, false));
    }
    if (fn && !body) { vec_push(&a, xstrdup("default")); vec_push(&a, xstrdup(say("Open"))); }
    vec_push(&a, NULL);
    l->actions = a.v;
    l->resident = n->resident;
    l->urgent = n->urgent;
    l->fn = fn;
    l->taken = n->taken;
    l->user = user;
    l->waiting = true;
    l->closing = false;
    send_waiting();
    return id;
}
bool notify_there(int id) { const Live *l = by_id(id); return l && !l->closing; }
void notify_close(int id) {
    Live *l = by_id(id);
    if (!l) return;
    if (l->flying) { l->closing = true; l->fn = NULL; free_texts(l); return; }
    if (l->server) close_on_server(l->server);
    forget(l);
}
void notify_end(void) {
    while (N.live.n) forget(&N.live.v[N.live.n - 1]);
    vec_free(&N.live);
    memset(&N, 0, sizeof N);
}
