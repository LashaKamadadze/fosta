// A D-Bus connection in the event loop: calls that answer later, signals,
// the owners of names, and the objects we offer. Survives a restart of the daemon.
#include "base/loop.h"
#include "sys/dbus.h"
#include "sys/sys.h"
#include "sys/parts.h"
#include <poll.h>
#include <unistd.h>

#define DRIVER "org.freedesktop.DBus"
#define DRIVER_PATH "/org/freedesktop/DBus"
#define ERR "org.freedesktop.DBus.Error."

typedef struct { u32 serial; int timer; ReplyFn fn; void *user; Bus *b; } Pending;
typedef struct { int id; char *sender, *path, *iface, *member; SignalFn fn; void *user; bool dead; } Match;
typedef struct { NameFn fn; void *user; } Watcher;
typedef struct { char *name, *owner; bool known; Vec(Watcher) fns; } Name;
typedef struct { char *path; const Iface *const *ifaces; ResolveFn resolve; void *user; } Object;

struct Bus {
    char *address;
    bool again, dead;
    Conn *c;
    int events;                // what the loop watches for
    int kick, retry;           // timers
    double wait;               // before the next attempt
    int busy, next_id;
    Vec(Pending *) pending;
    Vec(Match) matches;
    Vec(Name *) names;
    Vec(char *) own;
    Vec(Object) objects;
    Vec(Msg *) backlog;
};

static void lost(Bus *b);
static void run(Bus *b);
static void on_fd(int fd, int revents, void *user);

// ── Sending ─────────────────────────────────────────────────────
static void kicked(void *user) {
    Bus *b = user;
    b->kick = 0;
    run(b);
}
static void kick(Bus *b) { if (!b->kick) b->kick = loop_timer(0, kicked, b); }
static void watch(Bus *b) {
    int events = POLLIN | (b->c->out.n ? POLLOUT : 0);
    if (events != b->events) loop_watch(b->c->fd, b->events = events, on_fd, b);
}
static u32 transmit(Bus *b, Msg *m) {
    if (!b->c || b->dead) { msg_free(m); return 0; }
    u32 serial = conn_send(b->c, m);
    if (b->c->broken) kick(b);
    else watch(b);
    return serial;
}
void bus_send(Bus *b, Msg *m) {
    if (!b) { msg_free(m); return; }
    m->flags |= MSG_NO_REPLY;
    transmit(b, m);
}
static void fail(Pending *p, const char *name) {
    Msg none = {.serial = 1};
    Msg *m = msg_error(&none, name, "No answer");
    p->fn(p->b, m, p->user);
    msg_free(m);
    free(p);
}
static void drop_pending(Bus *b, const Pending *p) {
    for (int i = 0; i < b->pending.n; i++) if (b->pending.v[i] == p) { vec_del(&b->pending, i); return; }
}
static void timed_out(void *user) {
    Pending *p = user;
    drop_pending(p->b, p);
    fail(p, p->serial ? ERR "NoReply" : ERR "Disconnected");
}
void bus_call(Bus *b, Msg *m, double timeout, ReplyFn fn, void *user) {
    Pending *p = xmalloc(sizeof *p);
    *p = (Pending){.fn = fn, .user = user, .b = b, .serial = transmit(b, m)};
    p->timer = loop_timer(p->serial ? timeout : 0, timed_out, p);
    vec_push(&b->pending, p);
}
static void later(Msg *m, void *user) { Bus *b = user; vec_push(&b->backlog, m); }
Msg *bus_call_wait(Bus *b, Msg *m, double timeout) {
    if (!b || !b->c) { msg_free(m); return NULL; }
    Msg *r = conn_call(b->c, m, timeout, later, b);
    if (b->backlog.n || b->c->broken || b->c->in.n > b->c->in_at) kick(b); // no more bytes need come for these
    watch(b);
    return r;
}
bool bus_alive(const Bus *b) { return b && b->c && !b->dead; }
const char *bus_name(const Bus *b) { return bus_alive(b) ? b->c->name : ""; }

// ── Names ───────────────────────────────────────────────────────
static Msg *driver_call(const char *member) { return msg_call(DRIVER, DRIVER_PATH, DRIVER, member); }
static Name *find_name(const Bus *b, const char *name) {
    for (int i = 0; i < b->names.n; i++) if (!strcmp(b->names.v[i]->name, name)) return b->names.v[i];
    return NULL;
}
static void set_owner(Bus *b, Name *n, const char *owner) {
    owner = owner && *owner ? owner : NULL;
    if (n->known && str_eq(n->owner, owner)) return;
    free(n->owner);
    n->owner = owner ? xstrdup(owner) : NULL;
    n->known = true;
    for (int i = 0; i < n->fns.n; i++) n->fns.v[i].fn(b, n->owner, n->fns.v[i].user);
}
static void got_owner(Bus *b, const Msg *r, void *user) {
    const char *owner = NULL;
    Rd rd = msg_read(r);
    if (r->type == MSG_RETURN) rd_get(&rd, "s", &owner);
    if (b->c && !b->dead) set_owner(b, user, owner);
}
static void ask_owner(Bus *b, Name *n) {
    Msg *m = driver_call("AddMatch");
    char rule[512];
    snprintf(rule, sizeof rule, "type='signal',sender='" DRIVER "',interface='" DRIVER "',member='NameOwnerChanged',arg0='%s'", n->name);
    msg_put(m, "s", rule);
    bus_send(b, m);
    m = driver_call("GetNameOwner");
    msg_put(m, "s", n->name);
    bus_call(b, m, 25, got_owner, n);
}
static Name *name_of(Bus *b, const char *name) {
    Name *n = find_name(b, name);
    if (n) return n;
    n = xcalloc(1, sizeof *n);
    n->name = xstrdup(name);
    vec_push(&b->names, n);
    if (b->c) ask_owner(b, n);
    return n;
}
void bus_watch_name(Bus *b, const char *name, NameFn fn, void *user) {
    Name *n = name_of(b, name);
    vec_push(&n->fns, ((Watcher){fn, user}));
    if (n->known) fn(b, n->owner, user);
}
const char *bus_owner(const Bus *b, const char *name) {
    const Name *n = b ? find_name(b, name) : NULL;
    return n ? n->owner : NULL;
}
static void request_name(Bus *b, const char *name) {
    Msg *m = driver_call("RequestName");
    msg_put(m, "su", name, 4u); // do not queue behind another owner
    bus_send(b, m);
}
void bus_own(Bus *b, const char *name) {
    for (int i = 0; i < b->own.n; i++) if (!strcmp(b->own.v[i], name)) return;
    vec_push(&b->own, xstrdup(name));
    request_name(b, name);
}
void bus_disown(Bus *b, const char *name) {
    for (int i = 0; i < b->own.n; i++) {
        if (strcmp(b->own.v[i], name)) continue;
        Msg *m = driver_call("ReleaseName");
        msg_put(m, "s", name);
        bus_send(b, m);
        free(b->own.v[i]);
        vec_del(&b->own, i);
        return;
    }
}

// ── Signals ─────────────────────────────────────────────────────
static void send_rule(Bus *b, const Match *x, const char *member) {
    Buf r = {0};
    buf_str(&r, "type='signal'");
    if (x->sender) buf_fmt(&r, ",sender='%s'", x->sender);
    if (x->path) buf_fmt(&r, ",path='%s'", x->path);
    if (x->iface) buf_fmt(&r, ",interface='%s'", x->iface);
    if (x->member) buf_fmt(&r, ",member='%s'", x->member);
    Msg *m = driver_call(member);
    msg_put(m, "s", r.p);
    bus_send(b, m);
    buf_free(&r);
}
static bool well_known(const char *name) { return name && *name != ':' && strcmp(name, DRIVER); }
static char *copy(const char *s) { return s ? xstrdup(s) : NULL; }
int bus_match(Bus *b, const char *sender, const char *path, const char *iface, const char *member, SignalFn fn, void *user) {
    // Asked before the rule is added, so the owner is known when the first signal comes
    if (well_known(sender)) name_of(b, sender);
    Match x = {++b->next_id, copy(sender), copy(path), copy(iface), copy(member), fn, user, false};
    vec_push(&b->matches, x);
    send_rule(b, &x, "AddMatch");
    return x.id;
}
static void match_free(Match *x) { free(x->sender); free(x->path); free(x->iface); free(x->member); }
static void sweep(Bus *b) {
    for (int i = b->matches.n - 1; i >= 0; i--)
        if (b->matches.v[i].dead) { match_free(&b->matches.v[i]); vec_del(&b->matches, i); }
}
void bus_unmatch(Bus *b, int id) {
    for (int i = 0; i < b->matches.n; i++) {
        Match *x = &b->matches.v[i];
        if (x->id != id || x->dead) continue;
        x->dead = true;
        send_rule(b, x, "RemoveMatch");
    }
    if (!b->busy) sweep(b);
}
static bool wanted(Bus *b, const Match *x, const Msg *m) {
    // A signal sent straight to us needs no rule, so the sender is checked here as well
    const char *from = well_known(x->sender) ? bus_owner(b, x->sender) : x->sender;
    return !x->dead && (!x->sender || (from && str_eq(from, m->sender))) && (!x->path || str_eq(x->path, m->path)) &&
           (!x->iface || str_eq(x->iface, m->iface)) && (!x->member || str_eq(x->member, m->member));
}
static void on_signal(Bus *b, const Msg *m) {
    if (str_eq(m->sender, DRIVER) && str_eq(m->member, "NameOwnerChanged") && str_eq(m->sig, "sss")) {
        Rd r = msg_read(m);
        const char *name, *now;
        Name *n = rd_get(&r, "sss", &name, NULL, &now) ? find_name(b, name) : NULL;
        if (n) set_owner(b, n, now);
    }
    for (int i = 0, n = b->matches.n; i < n && !b->dead; i++) {
        const Match *x = &b->matches.v[i];
        if (wanted(b, x, m)) x->fn(b, m, x->user);
    }
}

// ── Objects ─────────────────────────────────────────────────────
static void export(Bus *b, Object o) {
    for (int i = 0; i < b->objects.n; i++) {
        Object *x = &b->objects.v[i];
        if (strcmp(x->path, o.path) || !x->resolve != !o.resolve) continue;
        free(x->path);
        vec_del(&b->objects, i);
        break;
    }
    if (o.ifaces || o.resolve) vec_push(&b->objects, o);
    else free(o.path);
}
void bus_export(Bus *b, const char *path, const Iface *const *ifaces, void *user) { export(b, (Object){xstrdup(path), ifaces, NULL, user}); }
void bus_export_tree(Bus *b, const char *prefix, ResolveFn fn, void *user) { export(b, (Object){xstrdup(prefix), NULL, fn, user}); }

void call_fail(Call *c, const char *error, const char *text) { c->error = error; c->error_text = text; }

static bool under(const char *path, const char *parent) {
    size_t n = strcmp(parent, "/") ? strlen(parent) : 0;
    return !strncmp(path, parent, n) && path[n] == '/' && path[n + 1];
}
static const Iface *const *lookup(Bus *b, const char *path, void **user) {
    for (int i = 0; i < b->objects.n; i++) {
        const Object *o = &b->objects.v[i];
        *user = o->user;
        if (o->ifaces && !strcmp(o->path, path)) return o->ifaces;
        if (!o->resolve || !under(path, o->path)) continue;
        const Iface *const *found = o->resolve(path, user);
        if (found) return found;
    }
    return NULL;
}
static bool has_children(const Bus *b, const char *path) {
    for (int i = 0; i < b->objects.n; i++) if (under(b->objects.v[i].path, path)) return true;
    return false;
}

static void describe_args(Buf *x, const char *sig, const char *direction, const char **names) {
    if (!sig) return;
    for (const char *s = sig, *end = s + strlen(s); s < end;) {
        const char *next = s; // one complete type
        for (int open = 0; next < end;) {
            char t = *next++;
            if (t == '(' || t == '{') open++;
            if (t == ')' || t == '}') open--;
            if (!open && t != 'a') break;
        }
        size_t n = strcspn(*names, " ");
        buf_str(x, "<arg");
        if (n) buf_str(x, " name=\""), buf_add(x, *names, n), buf_ch(x, '"');
        buf_fmt(x, " type=\"%.*s\"%s/>", (int)(next - s), s, direction);
        *names += n + ((*names)[n] == ' ');
        s = next;
    }
}
static void describe(Buf *x, const Iface *f) {
    buf_fmt(x, "<interface name=\"%s\">", f->name);
    for (const Method *m = f->methods; m && m->name; m++) {
        const char *names = m->args ? m->args : "";
        buf_fmt(x, "<method name=\"%s\">", m->name);
        describe_args(x, m->in, " direction=\"in\"", &names);
        describe_args(x, m->out, " direction=\"out\"", &names);
        buf_str(x, "</method>");
    }
    for (const SignalInfo *s = f->signals; s && s->name; s++) {
        const char *names = s->args ? s->args : "";
        buf_fmt(x, "<signal name=\"%s\">", s->name);
        describe_args(x, s->sig, "", &names);
        buf_str(x, "</signal>");
    }
    for (const Prop *p = f->props; p && p->name; p++)
        buf_fmt(x, "<property name=\"%s\" type=\"%s\" access=\"%s\"/>", p->name, p->sig, p->set ? "readwrite" : "read");
    buf_str(x, "</interface>");
}
static void describe_children(Buf *x, const Bus *b, const char *path) {
    Buf seen = {0}, name = {0}; // seen: "/one/two/"
    buf_ch(&seen, '/');
    for (int i = 0; i < b->objects.n; i++) {
        const char *p = b->objects.v[i].path;
        if (!under(p, path)) continue;
        p += strcmp(path, "/") ? strlen(path) + 1 : 1;
        buf_drop(&name, name.n);
        buf_ch(&name, '/');
        buf_add(&name, p, strcspn(p, "/"));
        buf_ch(&name, '/');
        if (strstr(seen.p, name.p)) continue;
        buf_str(&seen, name.p + 1);
        name.p[name.n - 1] = 0;
        buf_fmt(x, "<node name=\"%s\"/>", name.p + 1);
    }
    buf_free(&seen);
    buf_free(&name);
}

static void do_introspect(Call *c);
static void do_get(Call *c);
static void do_set(Call *c);
static void do_get_all(Call *c);
static void do_ping(Call *c) { (void)c; }
static void do_machine(Call *c) {
    Buf id = {0};
    read_file("/etc/machine-id", &id);
    if (id.n >= 32) id.p[32] = 0, msg_put(c->out, "s", id.p);
    else call_fail(c, "Failed", "This machine has no id");
    buf_free(&id);
}
static const Iface standard[] = {
    {DRIVER ".Introspectable", (const Method[]){{"Introspect", "", "s", "xml", do_introspect}, {0}}, NULL, NULL},
    {DRIVER ".Properties", (const Method[]){{"Get", "ss", "v", "interface property value", do_get}, {"Set", "ssv", "", "interface property value", do_set},
        {"GetAll", "s", "a{sv}", "interface properties", do_get_all}, {0}}, NULL,
        (const SignalInfo[]){{"PropertiesChanged", "sa{sv}as", "interface changed invalidated"}, {0}}},
    {DRIVER ".Peer", (const Method[]){{"Ping", "", "", "", do_ping}, {"GetMachineId", "", "s", "id", do_machine}, {0}}, NULL, NULL},
};

static void do_introspect(Call *c) {
    void *user;
    const Iface *const *f = lookup(c->bus, c->path, &user);
    Buf x = {0};
    buf_str(&x, "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
                "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n<node>");
    for (int i = 0; f && i < COUNT(standard); i++) describe(&x, &standard[i]);
    for (; f && *f; f++) describe(&x, *f);
    describe_children(&x, c->bus, c->path);
    buf_str(&x, "</node>");
    msg_put(c->out, "s", x.p);
    buf_free(&x);
}
static const Iface *find_iface(Call *c, const char *name) {
    const Iface *const *f = lookup(c->bus, c->path, &c->user);
    for (; f && *f; f++) if (!strcmp((*f)->name, name)) return *f;
    call_fail(c, "UnknownInterface", "No such interface here");
    return NULL;
}
static const Prop *find_prop(Call *c) {
    const char *iface, *name;
    if (!rd_get(&c->in, "ss", &iface, &name)) return NULL;
    const Iface *f = find_iface(c, iface);
    for (const Prop *p = f ? f->props : NULL; p && p->name; p++) if (!strcmp(p->name, name)) return p;
    if (f) call_fail(c, "UnknownProperty", "No such property");
    return NULL;
}
static void write_prop(Call *c, const Prop *p) {
    msg_open_variant(c->out, p->sig);
    p->get(c);
    msg_close(c->out);
}
static void do_get(Call *c) {
    const Prop *p = find_prop(c);
    if (p) write_prop(c, p);
}
static void do_set(Call *c) {
    const Prop *p = find_prop(c);
    Rd v;
    if (!p) return;
    if (!p->set) { call_fail(c, "PropertyReadOnly", "This property cannot be set"); return; }
    if (!rd_into(&c->in, &v) || strncmp(v.sig, p->sig, (size_t)(v.sig_end - v.sig)) || p->sig[v.sig_end - v.sig]) {
        call_fail(c, "InvalidArgs", "The value has the wrong type");
        return;
    }
    c->in = v;
    p->set(c);
}
static void do_get_all(Call *c) {
    const char *name;
    if (!rd_get(&c->in, "s", &name)) return;
    const Iface *f = find_iface(c, name);
    msg_open_array(c->out, "{sv}");
    for (const Prop *p = f ? f->props : NULL; p && p->name; p++) {
        msg_open_struct(c->out, NULL);
        msg_put(c->out, "s", p->name);
        write_prop(c, p);
        msg_close(c->out);
    }
    msg_close(c->out);
}

static const Method *find_method(const Iface *f, const char *name) {
    for (const Method *m = f->methods; m && m->name; m++) if (!strcmp(m->name, name)) return m;
    return NULL;
}
static void answer(Call *c) {
    const Msg *q = c->msg;
    const Iface *const *f = lookup(c->bus, c->path, &c->user);
    if (!f && !has_children(c->bus, c->path)) { call_fail(c, "UnknownObject", "No such object"); return; }
    const Method *m = NULL;
    bool iface = false;
    for (int i = 0; !m && i < COUNT(standard); i++)
        if (!q->iface || !strcmp(q->iface, standard[i].name)) iface = true, m = find_method(&standard[i], q->member);
    for (; !m && f && *f; f++)
        if (!q->iface || !strcmp(q->iface, (*f)->name)) iface = true, m = find_method(*f, q->member);
    if (!m) { call_fail(c, iface ? "UnknownMethod" : "UnknownInterface", "No such method"); return; }
    if (strcmp(q->sig, m->in ? m->in : "")) { call_fail(c, "InvalidArgs", "The arguments have the wrong types"); return; }
    m->fn(c);
}
static void on_call(Bus *b, const Msg *q) {
    Call c = {.bus = b, .msg = q, .path = q->path, .in = msg_read(q), .out = msg_reply(q)};
    answer(&c);
    if (!c.error && (c.out->bad || c.out->depth)) call_fail(&c, "Failed", "The answer could not be written");
    if (c.error) {
        char name[256];
        snprintf(name, sizeof name, "%s%s", strchr(c.error, '.') ? "" : ERR, c.error);
        msg_free(c.out);
        c.out = msg_error(q, name, c.error_text);
    }
    if (q->flags & MSG_NO_REPLY) msg_free(c.out);
    else transmit(b, c.out);
}

// ── Receiving ───────────────────────────────────────────────────
static void on_reply(Bus *b, const Msg *m) {
    for (int i = 0; i < b->pending.n; i++) {
        Pending *p = b->pending.v[i];
        if (p->serial != m->reply_to) continue;
        vec_del(&b->pending, i);
        loop_cancel(p->timer);
        p->fn(b, m, p->user);
        free(p);
        return;
    }
}
static Msg *next(Bus *b) {
    if (!b->backlog.n) return conn_next(b->c);
    Msg *m = b->backlog.v[0];
    vec_del(&b->backlog, 0);
    return m;
}
static void run(Bus *b) {
    b->busy++;
    for (Msg *m; !b->dead && b->c && (m = next(b));) {
        if (m->type == MSG_CALL) on_call(b, m);
        else if (m->type == MSG_SIGNAL) on_signal(b, m);
        else if (m->type == MSG_RETURN || m->type == MSG_ERROR) on_reply(b, m);
        msg_free(m);
    }
    if (!b->dead && b->c && b->c->broken) lost(b);
    b->busy--;
    if (b->busy) return;
    sweep(b);
    if (b->dead) bus_close(b);
}
static void on_fd(int fd, int revents, void *user) {
    Bus *b = user;
    (void)fd;
    if (revents & POLLOUT) conn_flush(b->c);
    if (!b->c->broken) watch(b);
    if (revents & ~POLLOUT) conn_fill(b->c);
    run(b);
}

// ── Coming and going ────────────────────────────────────────────
static void join(Bus *b) {
    b->wait = 0.5;
    b->events = 0;
    watch(b);
    for (int i = 0; i < b->names.n; i++) ask_owner(b, b->names.v[i]);
    for (int i = 0; i < b->matches.n; i++) if (!b->matches.v[i].dead) send_rule(b, &b->matches.v[i], "AddMatch");
    for (int i = 0; i < b->own.n; i++) request_name(b, b->own.v[i]);
}
static void retry(void *user) {
    Bus *b = user;
    b->retry = 0;
    if ((b->c = conn_open(b->address, 0.5))) { join(b); return; }
    b->wait = MIN(b->wait * 2, 60);
    b->retry = loop_timer(b->wait, retry, b);
}
static void hang_up(Bus *b) {
    if (b->c) {
        loop_unwatch(b->c->fd);
        conn_close(b->c);
        b->c = NULL;
    }
    for (int i = 0; i < b->backlog.n; i++) msg_free(b->backlog.v[i]);
    b->backlog.n = 0;
    // Only those that wait now: a callback may well call again
    Vec(Pending *) old = {b->pending.v, b->pending.n, b->pending.cap};
    memset(&b->pending, 0, sizeof b->pending);
    for (int i = 0; i < old.n; i++) loop_cancel(old.v[i]->timer);
    for (int i = 0; i < old.n; i++) fail(old.v[i], ERR "Disconnected");
    vec_free(&old);
}
static void lost(Bus *b) {
    log_msg("dbus: lost %s", b->address);
    hang_up(b);
    for (int i = 0; i < b->names.n; i++) set_owner(b, b->names.v[i], NULL), b->names.v[i]->known = false;
    if (b->again && !b->dead && !b->retry) b->retry = loop_timer(b->wait, retry, b);
}
Bus *bus_open(const char *address, bool again) {
    Conn *c = conn_open(address, 2);
    if (!c) return NULL;
    Bus *b = xcalloc(1, sizeof *b);
    b->address = xstrdup(address);
    b->again = again;
    b->c = c;
    join(b);
    return b;
}
void bus_close(Bus *b) {
    if (!b) return;
    b->dead = true;
    if (b->busy) return; // run() comes back here
    b->busy++;
    while (b->c || b->pending.n) hang_up(b);
    loop_cancel(b->kick);
    loop_cancel(b->retry);
    for (int i = 0; i < b->matches.n; i++) match_free(&b->matches.v[i]);
    for (int i = 0; i < b->names.n; i++) {
        Name *n = b->names.v[i];
        free(n->name); free(n->owner);
        vec_free(&n->fns);
        free(n);
    }
    for (int i = 0; i < b->own.n; i++) free(b->own.v[i]);
    for (int i = 0; i < b->objects.n; i++) free(b->objects.v[i].path);
    vec_free(&b->pending); vec_free(&b->matches); vec_free(&b->names); vec_free(&b->own);
    vec_free(&b->objects); vec_free(&b->backlog);
    free(b->address);
    free(b);
}

// ── The session bus ─────────────────────────────────────────────
static Bus *session;
Bus *bus_session(void) { return session; }
bool bus_start(void) {
    if (session) return bus_alive(session);
    char *address = dbus_session_address();
    if (address) session = bus_open(address, true);
    free(address);
    if (session) portal_begin(session);
    return session != NULL;
}
void sys_stop(void) {
    Bus *b = session;
    notify_end();
    tray_end();
    portal_end();
    instance_end();
    events_end();
    keyring_end();
    a11y_end();
    session = NULL;
    bus_close(b);
}
