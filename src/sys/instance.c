// One running program: org.freedesktop.Application on the session bus, or a
// socket in the runtime directory without one. And starting at login.
#include "base/loop.h"
#include "sys/parts.h"
#include "sys/sys.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#define APP_IFACE "org.freedesktop.Application"
#define COMMAND "command-line" // our own action: every argument, as typed

enum { MAX_ARGS = 1000, MAX_CALL = 1 << 20, MAX_GUESTS = 8 };

typedef struct { int fd, timer; Buf in; } Guest;
static struct {
    void (*fn)(int, char **, const char *, void *);
    void *user;
    int guard, listener; // + 1, so that 0 is none
    char socket[108];
    Vec(Guest *) guests;
} I;

// ── Arguments ───────────────────────────────────────────────────
typedef Vec(char *) Args;
static void args_free(Args *a) {
    for (int i = 0; i < a->n; i++) free(a->v[i]);
    vec_free(a);
}
static void deliver(Args *a, const char *token) {
    vec_push(a, NULL);
    if (I.fn) I.fn(a->n - 1, a->v, token && *token ? token : NULL, I.user);
    args_free(a);
}
static bool has_scheme(const char *s) {
    size_t n = strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+-.");
    return n > 1 && s[n] == ':';
}
static char *from_uri(const char *s) {
    char *path = uri_to_path(s);
    return path ? path : xstrdup(s);
}
static char *absolute(const char *s) { // the running one may stand in another directory
    if (str_istarts(s, "file://")) return from_uri(s);
    if (*s == '/' || *s == '-' || !*s || has_scheme(s)) return xstrdup(s);
    char *real = realpath(s, NULL);
    return real ? real : xstrdup(s);
}

// ── What others may ask of us ───────────────────────────────────
static const char *token_in(Rd dict) {
    const char *t = rd_find_str(dict, "activation-token");
    return t ? t : rd_find_str(dict, "desktop-startup-id");
}
static void m_activate(Call *c) {
    Rd platform;
    Args a = {0};
    if (!rd_into(&c->in, &platform)) return;
    vec_push(&a, xstrdup("fosta"));
    deliver(&a, token_in(platform));
}
static void m_open(Call *c) {
    Rd uris, platform;
    Args a = {0};
    if (!rd_into(&c->in, &uris) || !rd_into(&c->in, &platform)) return;
    vec_push(&a, xstrdup("fosta"));
    for (const char *s; a.n < MAX_ARGS && rd_more(&uris) && rd_get(&uris, "s", &s);)
        if (*s != '-') vec_push(&a, from_uri(s)); // an address is never an option
    deliver(&a, token_in(platform));
}
static void m_action(Call *c) {
    const char *name;
    Rd params, platform, v, list;
    Args a = {0};
    if (!rd_get(&c->in, "s", &name) || !rd_into(&c->in, &params) || !rd_into(&c->in, &platform)) return;
    bool command = !strcmp(name, COMMAND);
    if (!*name || strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != strlen(name)) {
        call_fail(c, "InvalidArgs", "Not the name of an action");
        return;
    }
    if (!command) {
        char option[300];
        vec_push(&a, xstrdup("fosta"));
        snprintf(option, sizeof option, "--%s", name);
        vec_push(&a, xstrdup(option));
    }
    while (rd_more(&params) && rd_into(&params, &v)) {
        const char *s;
        if (rd_type(&v) == 's' && rd_get(&v, "s", &s) && a.n < MAX_ARGS) vec_push(&a, xstrdup(s));
        else if (command && rd_type(&v) == 'a' && !strcmp(v.sig, "as") && rd_into(&v, &list))
            while (a.n < MAX_ARGS && rd_more(&list) && rd_get(&list, "s", &s)) vec_push(&a, xstrdup(s));
    }
    if (!a.n) vec_push(&a, xstrdup("fosta"));
    deliver(&a, token_in(platform));
}
static const Iface app_iface = {APP_IFACE, (const Method[]){{"Activate", "a{sv}", "", "platform_data", m_activate},
    {"Open", "asa{sv}", "", "uris platform_data", m_open}, {"ActivateAction", "sava{sv}", "", "action_name parameter platform_data", m_action},
        {0}}, NULL, NULL};

static const char *our_token(void) {
    const char *t = getenv("XDG_ACTIVATION_TOKEN");
    return t && *t ? t : getenv("DESKTOP_STARTUP_ID");
}
static void app_path(char out[128]) { // ge.fosta.Mail: /ge/fosta/Mail
    snprintf(out, 128, "/%s", APP_ID);
    for (char *p = out; *p; p++) if (*p == '.') *p = '/';
}
// 1 passed on, 0 there is nobody, -1 no answer: it hangs, or is ending and keeps its name until its work is done
static int pass_on(Bus *b, const Args *a) {
    char path[128];
    app_path(path);
    Msg *m = msg_call(APP_ID, path, APP_IFACE, "ActivateAction");
    m->flags |= MSG_NO_AUTOSTART;
    msg_put(m, "s", COMMAND);
    msg_open_array(m, "v");
    msg_put(m, "v", "as", a->v);
    msg_close(m);
    msg_open_array(m, "{sv}");
    const char *token = our_token();
    if (token && *token) {
        msg_open_struct(m, NULL);
        msg_put(m, "sv", "activation-token", "s", token);
        msg_close(m);
    }
    msg_close(m);
    Msg *r = bus_call_wait(b, m, 5);
    bool gone = r && r->type == MSG_ERROR && (str_ends(r->error, ".ServiceUnknown") || str_ends(r->error, ".NameHasNoOwner"));
    int passed = r && r->type == MSG_RETURN ? 1 : gone ? 0 : -1;
    msg_free(r);
    return passed;
}
// An ending program lets go of its name when its work is done (engine_stop: 8 s at most, and what the disk needs)
enum { ENDS = 12 };
static bool silent; // the first one is there and does not answer
bool instance_silent(void) { return silent; }
static void name_owner(Bus *b, char out[256]) { // ":1.42"; "" for nobody
    Msg *m = msg_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner");
    msg_put(m, "s", APP_ID);
    Msg *r = bus_call_wait(b, m, 2);
    const char *who = NULL;
    Rd rd = r ? msg_read(r) : (Rd){0};
    snprintf(out, 256, "%s", r && r->type == MSG_RETURN && rd_get(&rd, "s", &who) ? who : "");
    msg_free(r);
}
static int by_bus(Bus *b, const Args *a) { // 1 first, 0 passed on or no answer, -1 the bus does not answer
    static const Iface *const ifaces[] = {&app_iface, NULL};
    char path[128], deaf[256] = "", now[256]; // deaf: who has been asked and has not answered
    app_path(path);
    bus_export(b, path, ifaces, NULL); // before the name: calls may come at once
    double until = 0;
    for (int tries = 0; until ? now_s() < until : tries < 3; tries++) {
        Msg *m = msg_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName");
        msg_put(m, "su", APP_ID, 4u);
        Msg *r = bus_call_wait(b, m, 2);
        u32 code = 0;
        Rd rd = r ? msg_read(r) : (Rd){0};
        bool ok = r && r->type == MSG_RETURN && rd_get(&rd, "u", &code);
        msg_free(r);
        if (!ok) return -1;
        if (code == 1 || code == 4) { bus_own(b, APP_ID); return 1; } // also when the first has gone meanwhile: what was clicked is ours to show then (489)
        name_owner(b, now);
        if (!*now) continue;
        if (!str_eq(now, deaf)) { // or another one that waited like us was quicker, and takes what we have
            int passed = pass_on(b, a);
            if (passed > 0) return 0;
            if (passed < 0) snprintf(deaf, sizeof deaf, "%s", now), until = until ? until : now_s() + ENDS;
        }
        if (until) usleep(100000);
    }
    silent = until;
    return until ? 0 : -1;
}

// ── Without a bus ───────────────────────────────────────────────
// One call: length (4 bytes, ours), then token NUL argument NUL argument NUL; answered with one byte
static void guest_free(Guest *g) {
    for (int i = 0; i < I.guests.n; i++) if (I.guests.v[i] == g) { vec_del(&I.guests, i); break; }
    loop_unwatch(g->fd);
    loop_cancel(g->timer);
    close(g->fd);
    buf_free(&g->in);
    free(g);
}
static void guest_late(void *user) { guest_free(user); }
static void on_guest(int fd, int revents, void *user) {
    (void)revents;
    Guest *g = user;
    char data[4096];
    ssize_t n = read(fd, data, sizeof data);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n > 0) buf_add(&g->in, data, (size_t)n);
    u32 size = 0;
    if (g->in.n >= 4) memcpy(&size, g->in.p, 4);
    if (n <= 0 || size > MAX_CALL || (size && g->in.n > size + 4)) { guest_free(g); return; }
    if (g->in.n < 4 || g->in.n < size + 4) return;
    Buf b = g->in;
    g->in = (Buf){0};
    if (send(fd, "", 1, MSG_NOSIGNAL) < 0) log_msg("instance: %s", strerror(errno));
    guest_free(g);
    Args a = {0};
    if (size && !b.p[b.n - 1]) {
        const char *token = b.p + 4;
        for (const char *p = token + strlen(token) + 1; p < b.p + b.n && a.n < MAX_ARGS; p += strlen(p) + 1) vec_push(&a, xstrdup(p));
        if (a.n) deliver(&a, token);
    }
    args_free(&a);
    buf_free(&b);
}
static void on_connect(int fd, int revents, void *user) {
    (void)revents; (void)user;
    int c = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    struct ucred who = {0};
    socklen_t n = sizeof who;
    if (c < 0) return;
    if (I.guests.n >= MAX_GUESTS || getsockopt(c, SOL_SOCKET, SO_PEERCRED, &who, &n) || who.uid != getuid()) { close(c); return; }
    Guest *g = xcalloc(1, sizeof *g);
    g->fd = c;
    g->timer = loop_timer(3, guest_late, g);
    vec_push(&I.guests, g);
    loop_watch(c, POLLIN, on_guest, g);
}
static int socket_say(const struct sockaddr_un *at, const Args *a) { // 1 taken, 0 nobody there, -1 it has all of it and says nothing
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return 0;
    struct timeval limit = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    Buf b = {0};
    const char *token = our_token();
    buf_add(&b, "\0\0\0", 4);
    buf_add(&b, token ? token : "", token ? strlen(token) + 1 : 1);
    for (int i = 0; i < a->n - 1; i++) buf_add(&b, a->v[i], strlen(a->v[i]) + 1);
    u32 size = (u32)(b.n - 4);
    memcpy(b.p, &size, 4);
    bool ok = !connect(fd, (const struct sockaddr *)at, sizeof *at);
    for (size_t sent = 0; ok && sent < b.n;) {
        ssize_t n = send(fd, b.p + sent, b.n - sent, MSG_NOSIGNAL);
        if (n > 0) sent += (size_t)n;
        else ok = n < 0 && errno == EINTR;
    }
    char yes;
    int said = !ok ? 0 : read(fd, &yes, 1) == 1 ? 1 : -1;
    buf_free(&b);
    close(fd);
    return said;
}
// In a folder of the whole session, where the program otherwise writes nothing: these three go around its own lock (self.c)
typedef struct { const char *path; const struct sockaddr_un *at; int fd; } Place;
static void place_guard(void *user) { Place *p = user; p->fd = open(p->path, O_RDWR | O_CREAT | O_CLOEXEC, 0600); }
static void place_socket(void *user) {
    Place *p = user;
    unlink(p->at->sun_path);
    p->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (p->fd < 0 || (!bind(p->fd, (const struct sockaddr *)p->at, sizeof *p->at) && !chmod(p->at->sun_path, 0600) && !listen(p->fd, 8))) return;
    close(p->fd);
    p->fd = -1;
}
static void place_gone(void *path) { unlink(path); }
static bool by_socket(const Args *a) {
    const char *run = getenv("XDG_RUNTIME_DIR");
    struct sockaddr_un at = {.sun_family = AF_UNIX};
    char path[200];
    if (!run || *run != '/' || snprintf(at.sun_path, sizeof at.sun_path, "%s/" APP_ID ".sock", run) >= (int)sizeof at.sun_path) return true;
    // The lock tells who is first, and goes with its process; a socket left behind tells nothing
    snprintf(path, sizeof path, "%s/" APP_ID ".lock", run);
    Place p = {.path = path, .at = &at};
    run_outside(place_guard, &p);
    int guard = p.fd;
    if (guard < 0) return true;
    int said = 0;
    for (double until = now_s() + 5 + ENDS; flock(guard, LOCK_EX | LOCK_NB);) {
        // It may have the lock and not listen yet, or be ending. What it has once it is not given again: when it wakes up it would open it as often
        if (!said) said = socket_say(&at, a);
        if (said > 0 || (silent = now_s() > until)) { close(guard); return false; }
        usleep(50000);
    }
    run_outside(place_socket, &p);
    if (p.fd >= 0) {
        loop_watch(p.fd, POLLIN, on_connect, NULL);
        I.listener = p.fd + 1;
        snprintf(I.socket, sizeof I.socket, "%s", at.sun_path);
    }
    I.guard = guard + 1;
    return true;
}

bool single_instance(int argc, char **argv, void (*fn)(int, char **, const char *, void *), void *user) {
    Args a = {0};
    for (int i = 0; i < argc && i < MAX_ARGS; i++) vec_push(&a, i ? absolute(argv[i]) : xstrdup(argv[i]));
    vec_push(&a, NULL);
    I.fn = fn;
    I.user = user;
    int first = bus_start() ? by_bus(bus_session(), &a) : -1;
    bool yes = first >= 0 ? first : by_socket(&a);
    args_free(&a);
    return yes;
}
void instance_say(const char *text) { // of a second one, that has no window and will not get one
    fprintf(stderr, "%s\n", text);
    if (!bus_session()) return;
    Msg *m = msg_call("org.freedesktop.Notifications", "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "Notify");
    m->flags |= MSG_NO_AUTOSTART;
    msg_put(m, "susss", APP_NAME, 0u, APP_ID, APP_NAME, text);
    msg_open_array(m, "s");
    msg_close(m);
    msg_open_array(m, "{sv}");
    msg_close(m);
    msg_put(m, "i", -1);
    msg_free(bus_call_wait(bus_session(), m, 2));
}
void instance_end(void) {
    while (I.guests.n) guest_free(I.guests.v[0]);
    vec_free(&I.guests);
    if (I.listener) {
        loop_unwatch(I.listener - 1);
        close(I.listener - 1);
        run_outside(place_gone, I.socket);
    }
    if (I.guard) close(I.guard - 1);
    memset(&I, 0, sizeof I);
}

// ── Start at login ──────────────────────────────────────────────
static void autostart_path(char out[1200], const char *file) {
    const char *config = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    if (dirs_here()) snprintf(out, 1200, "%.1000s/autostart%s", dir_config(), file); // the demo's: nobody reads it
    else if (config && *config == '/') snprintf(out, 1200, "%.1000s/autostart%s", config, file);
    else snprintf(out, 1200, "%.1000s/.config/autostart%s", home && *home ? home : "/tmp", file);
}
// By name where that finds us: the path of a Nix build is gone after the next update
static char *our_command(void) {
    char exe[1024], found[1300];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return xstrdup("fosta");
    exe[n] = 0;
    const char *name = strrchr(exe, '/') + 1, *path = getenv("PATH");
    struct stat ours, st;
    bool wrapped = *name == '.'; // Nix calls the program behind a wrapper .fosta-wrapped
    if (wrapped) name = "fosta";
    if (stat(exe, &ours)) path = NULL;
    for (const char *p = path; p && *p;) {
        size_t len = strcspn(p, ":");
        snprintf(found, sizeof found, "%.*s/%.200s", (int)MIN(len, 1000), p, name);
        if (len && *p == '/' && !access(found, X_OK) && !stat(found, &st) && (wrapped || (st.st_ino == ours.st_ino && st.st_dev == ours.st_dev)))
            return xstrdup(name);
        p += len + (p[len] == ':');
    }
    // Quoted as the desktop entry specification wants it, with its second round of escapes for the file
    Buf b = {0};
    buf_ch(&b, '"');
    for (const char *p = exe; *p; p++) {
        if (strchr("\"`$", *p)) buf_str(&b, "\\\\");
        if (*p == '\\') buf_str(&b, "\\\\\\");
        if (*p == '%') buf_ch(&b, '%');
        buf_ch(&b, *p);
    }
    buf_ch(&b, '"');
    return b.p;
}
bool autostart_get(void) {
    char path[1200];
    Buf b = {0};
    autostart_path(path, "/" APP_ID ".desktop");
    bool on = read_file(path, &b) && b.p && strstr(b.p, "[Desktop Entry]") && !strstr(b.p, "\nHidden=true") &&
        !strstr(b.p, "\nX-GNOME-Autostart-enabled=false");
    buf_free(&b);
    return on;
}
typedef struct { const char *path, *dir; const Buf *text; } Autostart;
static void autostart_do(void *user) { // that folder is the desktop's, not ours
    const Autostart *a = user;
    if (!a->text) unlink(a->path);
    else if (!make_dirs(a->dir) || !write_file(a->path, a->text->p, a->text->n, 0644)) log_msg("autostart: %s", strerror(errno));
}
void autostart_set(bool on, bool hidden) {
    char path[1200], dir[1200];
    autostart_path(path, "/" APP_ID ".desktop");
    autostart_path(dir, "");
    if (!on) { run_outside(autostart_do, &(Autostart){path, dir, NULL}); return; }
    char *command = our_command();
    Buf b = {0};
    buf_fmt(&b, "[Desktop Entry]\nType=Application\nName=" APP_NAME "\nIcon=" APP_ID "\nExec=%s%s\nX-GNOME-Autostart-enabled=true\n",
            command, hidden ? " --hidden" : "");
    run_outside(autostart_do, &(Autostart){path, dir, &b});
    buf_free(&b);
    free(command);
}
