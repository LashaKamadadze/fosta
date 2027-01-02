// The desktop portals: light or dark, file dialogs, opening things elsewhere.
#include "base/loop.h"
#include "sys/parts.h"
#include "sys/sys.h"
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define SERVICE "org.freedesktop.portal.Desktop"
#define OBJECT "/org/freedesktop/portal/desktop"
#define P_(name) "org.freedesktop.portal." name
#define LOOK "org.freedesktop.appearance"

extern char **environ;

typedef struct { void (*fn)(int, void *); void *user; } Watcher;
typedef struct Request {
    int id;
    char *path;
    int match;
    void (*done)(struct Request *r, int response, const Rd *results); // response 0: yes, 1: cancelled, 2: failed; -1: no portal
    // What it was about, for the answer
    enum { ASK_OPEN, ASK_SAVE, ASK_FOLDER, ASK_URI, ASK_PATH } kind;
    union {
        void (*files)(char **, int, void *);
        void (*path)(const char *, void *);
    } fn;
    void *user;
    char *text, *token;
} Request;

static struct {
    int scheme;
    bool known;
    Vec(Watcher) watchers;
    Vec(Request *) requests;
    u32 serial;
    int next_id;
} P;

static atomic_bool is_there; // somebody here has heard a question about proxies, in this run: when it is away for a moment, or starts anew, that is no answer
static void (*ways_changed)(bool sure);
void portal_on_proxies(void (*fn)(bool sure)) { ways_changed = fn; }

// ── Light or dark ───────────────────────────────────────────────
static void set_scheme(u32 v) {
    int scheme = v <= 2 ? (int)v : 0;
    bool news = scheme != P.scheme;
    P.known = true;
    P.scheme = scheme;
    for (int i = 0; news && i < P.watchers.n; i++) P.watchers.v[i].fn(scheme, P.watchers.v[i].user);
}
static Msg *read_call(const char *member) {
    Msg *m = msg_call(SERVICE, OBJECT, P_("Settings"), member);
    msg_put(m, "ss", LOOK, "color-scheme");
    return m;
}
static bool take_scheme(const Msg *r) {
    Rd rd = msg_read(r), v;
    u32 n;
    if (r->type != MSG_RETURN || !rd_into(&rd, &v)) return false;
    while (rd_type(&v) == 'v') if (!rd_into(&v, &v)) return false; // Read, the old call, wraps it twice
    if (!rd_get(&v, "u", &n)) return false;
    set_scheme(n);
    return true;
}
static void got_scheme(Bus *b, const Msg *r, void *user) {
    if (take_scheme(r)) return;
    if (!user && str_eq(r->error, "org.freedesktop.DBus.Error.UnknownMethod")) bus_call(b, read_call("Read"), 25, got_scheme, "old");
    else P.known = true;
}
static void on_setting(Bus *b, const Msg *m, void *user) {
    (void)b; (void)user;
    Rd r = msg_read(m), v;
    const char *space, *key;
    u32 n;
    if (!rd_get(&r, "ss", &space, &key)) return;
    if (ways_changed && (strstr(space, "proxy") || strstr(key, "proxy"))) ways_changed(true);
    if (!strcmp(space, LOOK) && !strcmp(key, "color-scheme") && rd_into(&r, &v) && rd_get(&v, "u", &n)) set_scheme(n);
}
static void on_portal(Bus *b, const char *owner, void *user) {
    (void)user;
    if (owner) bus_call(b, read_call("ReadOne"), 25, got_scheme, NULL); // also after a restart: it may have changed
    if (owner && ways_changed) ways_changed(false);
}
void portal_begin(Bus *b) {
    bus_match(b, SERVICE, OBJECT, P_("Settings"), "SettingChanged", on_setting, NULL);
    bus_call(b, read_call("ReadOne"), 25, got_scheme, NULL); // starts the portal if need be
    bus_watch_name(b, SERVICE, on_portal, NULL);
}
int portal_color_scheme(void) {
    Bus *b = bus_session();
    if (!P.known && b) {
        // The first frame should have the right colours: a portal that runs answers in a millisecond
        P.known = true;
        Msg *m = read_call("ReadOne");
        m->flags |= MSG_NO_AUTOSTART;
        Msg *r = bus_call_wait(b, m, 0.08);
        if (r) take_scheme(r);
        msg_free(r);
    }
    return P.scheme;
}
void portal_on_color_scheme(void (*fn)(int, void *), void *user) { vec_push(&P.watchers, ((Watcher){fn, user})); }

// ── Requests: the answer comes as a signal from an object made for it ─
static void request_free(Request *r) {
    for (int i = 0; i < P.requests.n; i++) if (P.requests.v[i] == r) { vec_del(&P.requests, i); break; }
    if (r->match && bus_session()) bus_unmatch(bus_session(), r->match);
    free(r->path); free(r->text); free(r->token);
    free(r);
}
static void finish(Request *r, int response, const Rd *results) {
    r->done(r, response, results);
    request_free(r);
}
static Request *by_id(void *id) { // callbacks carry the number: the request may be gone by then
    for (int i = 0; i < P.requests.n; i++) if (P.requests.v[i]->id == (int)(intptr_t)id) return P.requests.v[i];
    return NULL;
}
static void *id_of(const Request *r) { return (void *)(intptr_t)r->id; }
static void on_response(Bus *b, const Msg *m, void *user) {
    (void)b;
    Request *r = by_id(user);
    Rd rd = msg_read(m), results;
    u32 code;
    if (r && rd_get(&rd, "u", &code) && rd_into(&rd, &results)) finish(r, code <= 1 ? (int)code : 2, &results);
}
static void expect(Bus *b, Request *r, const char *path) {
    if (r->match) bus_unmatch(b, r->match);
    free(r->path);
    r->path = xstrdup(path);
    r->match = bus_match(b, SERVICE, path, P_("Request"), "Response", on_response, id_of(r));
}
static void on_handle(Bus *b, const Msg *reply, void *user) {
    Request *r = by_id(user);
    Rd rd = msg_read(reply);
    const char *path;
    if (!r) return; // answered already
    if (reply->type != MSG_RETURN || !rd_get(&rd, "o", &path)) {
        log_msg("portal: %s", reply->error ? reply->error : "no handle");
        finish(r, -1, NULL);
    } else if (strcmp(path, r->path)) expect(b, r, path); // an old portal, with a name of its own
}
static void nobody(void *user) {
    Request *r = by_id(user);
    if (r) finish(r, -1, NULL);
}
static Request *request_new(int kind, void (*done)(Request *, int, const Rd *), void *user) {
    Request *r = xcalloc(1, sizeof *r);
    r->id = ++P.next_id;
    r->kind = kind;
    r->done = done;
    r->user = user;
    vec_push(&P.requests, r);
    return r;
}
// Opens the options, with the handle's name in them; the caller adds its own and calls request_send
static void request_options(Request *r, Msg *m) {
    char token[32], path[300];
    snprintf(token, sizeof token, "fosta%u", ++P.serial);
    int n = snprintf(path, sizeof path, OBJECT "/request/%s/%s", bus_name(bus_session()) + 1, token);
    for (int i = (int)strlen(OBJECT); i < n; i++) if (path[i] == '.') path[i] = '_';
    expect(bus_session(), r, path); // before the call, or the answer may come first
    msg_open_array(m, "{sv}");
    msg_open_struct(m, NULL);
    msg_put(m, "sv", "handle_token", "s", token);
    msg_close(m);
}
static void request_send(Request *r, Msg *m) {
    msg_close(m);
    bus_call(bus_session(), m, 25, on_handle, id_of(r));
}
static void option(Msg *m, const char *name, bool on) {
    msg_open_struct(m, NULL);
    msg_put(m, "sv", name, "b", on);
    msg_close(m);
}

// ── File dialogs ────────────────────────────────────────────────
static char *download_dir(void) {
    const char *home = getenv("HOME"), *config = getenv("XDG_CONFIG_HOME");
    char path[1100];
    Buf f = {0}, out = {0};
    home = home && *home == '/' ? home : "/tmp";
    if (config && *config == '/') snprintf(path, sizeof path, "%s/user-dirs.dirs", config);
    else snprintf(path, sizeof path, "%s/.config/user-dirs.dirs", home);
    read_file(path, &f);
    for (char *line = f.p; line && *line;) { // XDG_DOWNLOAD_DIR="$HOME/Downloads"
        char *end = strchrnul(line, '\n'), *next = *end ? end + 1 : end;
        *end = 0;
        line += strspn(line, " \t");
        if (str_starts(line, "XDG_DOWNLOAD_DIR=\"")) {
            line += 18;
            buf_drop(&out, out.n);
            if (str_starts(line, "$HOME")) buf_str(&out, home), line += 5;
            else if (*line != '/') line = "\"";
            for (; *line && *line != '"'; line++) {
                if (*line == '\\' && line[1]) line++;
                buf_ch(&out, *line);
            }
        }
        line = next;
    }
    buf_free(&f);
    if (!out.n) buf_fmt(&out, "%s/Downloads", home);
    make_dirs_chosen(out.p);
    return out.p;
}
static char *free_name(const char *name) { // in the download folder: "report (2).pdf"
    char *dir = download_dir();
    const char *dot = strrchr(name, '.');
    int stem = dot && dot > name ? (int)(dot - name) : (int)strlen(name);
    Buf b = {0};
    struct stat st;
    buf_fmt(&b, "%s/%s", dir, name);
    for (int i = 1; i < 10000 && !lstat(b.p, &st); i++) {
        buf_drop(&b, b.n);
        buf_fmt(&b, "%s/%.*s (%d)%s", dir, stem, name, i, name + stem);
    }
    free(dir);
    return b.p;
}
static void files_done(Request *r, int response, const Rd *results) {
    Vec(char *) paths = {0};
    Rd v, list;
    if (!response && results && rd_find(*results, "uris", &v) && rd_type(&v) == 'a' && rd_into(&v, &list))
        for (const char *s; rd_more(&list) && rd_get(&list, "s", &s);) {
            char *p = uri_to_path(s);
            if (p) vec_push(&paths, p);
        }
    char *first = paths.n ? paths.v[0] : NULL, *made = NULL;
    if (r->kind == ASK_OPEN) {
        if (r->fn.files) r->fn.files(paths.n ? paths.v : NULL, paths.n ? paths.n : response < 0 ? -1 : 0, r->user);
    } else {
        if (response < 0) first = made = r->kind == ASK_SAVE ? free_name(r->text) : download_dir();
        if (r->fn.path) r->fn.path(first, r->user);
    }
    for (int i = 0; i < paths.n; i++) free(paths.v[i]);
    vec_free(&paths);
    free(made);
}
static void dialog(Request *r, const char *member, const char *title, bool many) {
    if (!bus_alive(bus_session())) { loop_timer(0, nobody, id_of(r)); return; }
    Msg *m = msg_call(SERVICE, OBJECT, P_("FileChooser"), member);
    msg_put(m, "ss", "", title); // no parent: that needs a handle from the compositor
    request_options(r, m);
    if (r->kind == ASK_SAVE) {
        msg_open_struct(m, NULL);
        msg_put(m, "sv", "current_name", "s", r->text);
        msg_close(m);
    } else {
        option(m, "multiple", many);
        option(m, "directory", r->kind == ASK_FOLDER);
    }
    option(m, "modal", true);
    request_send(r, m);
}
void portal_open_files(bool many, void (*fn)(char **, int, void *), void *user) {
    Request *r = request_new(ASK_OPEN, files_done, user);
    r->fn.files = fn;
    dialog(r, "OpenFile", many ? say("Open files") : say("Open a file"), many);
}
void portal_save_file(const char *name, void (*fn)(const char *, void *), void *user) {
    Request *r = request_new(ASK_SAVE, files_done, user);
    Buf b = {0};
    file_name_clean(name, &b);
    r->text = b.p;
    r->fn.path = fn;
    dialog(r, "SaveFile", say("Save as"), false);
}
void portal_choose_folder(void (*fn)(const char *, void *), void *user) {
    Request *r = request_new(ASK_FOLDER, files_done, user);
    r->fn.path = fn;
    dialog(r, "OpenFile", say("Choose a folder"), false);
}

// ── The way out ─────────────────────────────────────────────────
// Over a connection of its own: the network asks from its threads, and may have to wait. Where a script (PAC) decides, the portal runs it.
// "" is an answer: there is no proxy. "?" (HTTP_NOBODY_TO_ASK): there is nobody here whose business that is. NULL is none: there is somebody, and he does not say
static bool nobody_to_ask(const Msg *r) { // no portal, and none that would be started; or an older one, that has no word for it
    static const char *const NAMES[] = {"ServiceUnknown", "NameHasNoOwner", "UnknownMethod", "UnknownInterface", "UnknownObject"};
    for (int i = 0; r && r->type == MSG_ERROR && r->error && !atomic_load(&is_there) && i < COUNT(NAMES); i++)
        if (str_starts(r->error, "org.freedesktop.DBus.Error.") && str_ends(r->error, NAMES[i])) return true;
    return false;
}
char *portal_proxies(const char *url) {
    char *address = dbus_session_address();
    if (!address || !dbus_there(address)) { free(address); return atomic_load(&is_there) ? NULL : xstrdup("?"); }
    Conn *c = conn_open(address, 5);
    free(address);
    if (!c) { log_msg("portal: no word about proxies: the bus does not answer"); return NULL; }
    Buf b = {0};
    Msg *m = msg_call(SERVICE, OBJECT, P_("ProxyResolver"), "Lookup");
    msg_put(m, "s", url);
    Msg *r = conn_call(c, m, 25, NULL, NULL);
    bool said = nobody_to_ask(r);
    if (!said) atomic_store(&is_there, true); // also an error, or silence, comes from somebody
    if (r && r->type == MSG_RETURN) {
        Rd rd = msg_read(r), list;
        said = str_eq(r->sig, "as") && rd_into(&rd, &list); // also an empty list has to be one of words
        const bool any = said && rd_more(&list);
        if (any) for (const char *s; b.n < 65536 && rd_more(&list) && rd_get(&list, "s", &s);) if (*s && !strchr(s, '\n')) buf_fmt(&b, "%s\n", s);
        said &= b.n || !any; // something, but nothing that can be read, is not "none"
    }
    if (!said) log_msg("portal: no word about proxies: %s", r && r->error ? r->error : r ? "nothing that can be read" : "no answer");
    const bool nobody = said && r && r->type != MSG_RETURN;
    msg_free(r);
    conn_close(c);
    if (said && !b.p) return xstrdup(nobody ? "?" : "");
    if (!said) buf_free(&b);
    return b.p;
}

// ── Opening ─────────────────────────────────────────────────────
static void *reap(void *pid) {
    waitpid((pid_t)(intptr_t)pid, NULL, 0);
    return NULL;
}
typedef struct { char *const *argv, *const *env; pid_t pid; int err; } Start;
static void start(void *user) {
    Start *s = user;
    posix_spawnattr_t a;
    posix_spawn_file_actions_t f;
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    posix_spawnattr_init(&a);
    posix_spawnattr_setflags(&a, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setsigmask(&a, &none);
    posix_spawnattr_setsigdefault(&a, &all);
    posix_spawn_file_actions_init(&f);
    posix_spawn_file_actions_addopen(&f, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&f, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclosefrom_np(&f, 3);
    s->err = posix_spawnp(&s->pid, s->argv[0], &f, &a, s->argv, s->env ? s->env : environ);
    posix_spawn_file_actions_destroy(&f);
    posix_spawnattr_destroy(&a);
    if (!s->err) dumps_as_before(s->pid);
}
bool sys_spawn(char *const argv[], char *const env[]) {
    Start s = {argv, env, 0, 0};
    sys_outside(start, &s); // what we may not do is none of its business
    if (s.err) { log_msg("start: %s: %s", argv[0], strerror(s.err)); return false; }
    pthread_t th;
    if (!pthread_create(&th, NULL, reap, (void *)(intptr_t)s.pid)) pthread_detach(th);
    return true;
}
static void xdg_open(const char *what, const char *token) {
    if (plat_headless && plat_headless()) { log_msg("open: %s", what); return; } // nothing may come up on somebody's screen
    Vec(char *) env = {0};
    char *t1 = NULL, *t2 = NULL;
    for (char **e = environ; *e; e++)
        if (!str_starts(*e, "XDG_ACTIVATION_TOKEN=") && !str_starts(*e, "DESKTOP_STARTUP_ID=")) vec_push(&env, *e);
    if (token && asprintf(&t1, "XDG_ACTIVATION_TOKEN=%s", token) > 0 && asprintf(&t2, "DESKTOP_STARTUP_ID=%s", token) > 0) {
        vec_push(&env, t1);
        vec_push(&env, t2);
    }
    vec_push(&env, NULL);
    sys_spawn((char *[]){"xdg-open", (char *)what, NULL}, env.v);
    vec_free(&env);
    free(t1);
    free(t2);
}
static void open_done(Request *r, int response, const Rd *results) {
    (void)results;
    if (response < 0 || response > 1) xdg_open(r->text, r->token);
}
static void put_token(Msg *m, const char *token) {
    if (!token || !*token) return;
    msg_open_struct(m, NULL);
    msg_put(m, "sv", "activation_token", "s", token);
    msg_close(m);
}
static bool uri_allowed(const char *uri, Buf *out) {
    static const char *const schemes[] = {"http://", "https://", "mailto:", "tel:"};
    bool ok = false;
    for (int i = 0; i < COUNT(schemes); i++) ok |= str_istarts(uri, schemes[i]) && uri[strlen(schemes[i])];
    if (!ok || strlen(uri) > 65536) return false;
    for (const char *p = uri; *p; p++) {
        u8 c = (u8)*p;
        if (c < 32 || c == 127) return false;
        if (c <= ' ' || c >= 128 || strchr("\"<>\\^`{|}", c)) buf_fmt(out, "%%%02X", c); // never valid as they are
        else buf_ch(out, *p);
    }
    return true;
}
void open_uri(const char *uri, const char *token) {
    Buf b = {0};
    if (!uri || !uri_allowed(uri, &b)) {
        log_msg("open: refused an address");
        buf_free(&b);
        return;
    }
    Request *r = request_new(ASK_URI, open_done, NULL);
    r->text = b.p;
    r->token = token && *token ? xstrdup(token) : NULL;
    if (!bus_alive(bus_session())) { nobody(id_of(r)); return; }
    Msg *m = msg_call(SERVICE, OBJECT, P_("OpenURI"), "OpenURI");
    msg_put(m, "ss", "", r->text);
    request_options(r, m);
    put_token(m, r->token);
    request_send(r, m);
}
// What a double click might run instead of show
static bool may_run(const char *path, const struct stat *st) {
    static const char *const bad[] = {".desktop", ".exe", ".msi", ".bat", ".cmd", ".com", ".scr", ".pif", ".lnk", ".ps1", ".vbs", ".js", ".jse", ".wsf", ".hta",
        ".jar", ".jnlp", ".appimage", ".run", ".sh", ".bash",
            ".zsh", ".fish", ".csh", ".py", ".pyw", ".pl", ".rb", ".flatpak", ".flatpakref", ".deb", ".rpm", ".reg"};
    if (S_ISREG(st->st_mode) && st->st_mode & 0111) return true;
    const char *dot = strrchr(path, '.');
    for (int i = 0; dot && i < COUNT(bad); i++) if (str_ieq(dot, bad[i])) return true;
    return false;
}
void open_path(const char *path) {
    struct stat st;
    char *real = path && !str_starts(path, "file:") ? realpath(path, NULL) : NULL;
    int fd = real ? open(real, O_RDONLY | O_CLOEXEC | O_NONBLOCK) : -1;
    if (fd < 0 || fstat(fd, &st) || !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))) {
        log_msg("open: cannot open the file");
        if (fd >= 0) close(fd);
        free(real);
        return;
    }
    bool folder = S_ISDIR(st.st_mode) || may_run(real, &st);
    Request *r = request_new(ASK_PATH, open_done, NULL);
    r->text = xstrdup(real);
    if (folder && S_ISREG(st.st_mode)) { // xdg-open gets the folder; the portal finds it from the file
        char *slash = strrchr(r->text, '/');
        slash[slash == r->text] = 0;
    }
    if (bus_alive(bus_session())) {
        Msg *m = msg_call(SERVICE, OBJECT, P_("OpenURI"), folder ? "OpenDirectory" : "OpenFile");
        msg_put(m, "sh", "", fd);
        request_options(r, m);
        request_send(r, m);
    } else nobody(id_of(r));
    close(fd);
    free(real);
}

void portal_end(void) {
    while (P.requests.n) request_free(P.requests.v[P.requests.n - 1]);
    vec_free(&P.requests);
    vec_free(&P.watchers);
    memset(&P, 0, sizeof P);
}
