// Secrets: org.freedesktop.secrets where it exists, else one sealed file. A
// service that is there but fails makes the call fail: never the file instead.
// The same when it was there before and is not running now.
//
// The file is <data>/secrets/store, mode 0600 in a directory of mode 0700. It
// is encrypted with a key made from this machine's TPM where we may use it,
// and from the machine's id. What that is worth, honestly:
//   - A copy of the file alone (a backup, a synced or stolen home directory)
//     cannot be opened elsewhere. With the TPM that holds even if the whole
//     disk was copied; without it, /etc/machine-id on the same disk is enough
//     to open it, so an unencrypted disk gives the secrets away.
//   - It does not protect from programs running as this user on this machine:
//     they can read the file and make the same key, as we do. Nothing short of
//     a password asked each time would, and that is the Secret Service's part.
//   - Clearing the TPM or changing the machine's id makes the file unreadable.
//     The passwords have to be typed again; the old file is kept aside.
#include "crypto/crypto.h"
#include "sys/dh.h"
#include "sys/parts.h"
#include "sys/sys.h"
#include "sys/tpm.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

// One at a time: with several accounts, only the first asks to unlock the keyring
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

// ── Why something failed ────────────────────────────────────────
static _Thread_local char why[400];
static _Thread_local bool full;
const char *secret_why(void) { return why; }
bool secret_full(void) { return full && *why; }
static void because(const char *fmt, ...) PRINTF(1, 2);
static void because(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    full = false;
    log_msg("secrets: %s", why);
}

static void wipe_free(char *s) {
    if (s) wipe(s, strlen(s));
    free(s);
}
static void buf_wipe(Buf *b) {
    if (b->p) wipe(b->p, b->cap);
    buf_free(b);
}

// ── The file ────────────────────────────────────────────────────
// "FOSTASEC", version 1, the kind of key; salt 16, nonce 12, tag 16; then the
// sealed text: account NUL kind NUL value NUL, and so on
enum { HEAD = 10, SALT = 16, NONCE = 12, TAG = 16, FRONT = HEAD + SALT + NONCE + TAG, MAX_STORE = 1 << 22 };
typedef enum { FILE_NONE, FILE_OPEN, FILE_SHUT, FILE_NO_CHIP, FILE_LATER } FileState; // shut: for good. later: the chip or the disk fails just now

static void store_path(char out[1100], const char *name) { snprintf(out, 1100, "%s/secrets%s%s", dir_data(), *name ? "/" : "", name); }

static TpmAnswer machine_key(char kind, const u8 salt[SALT], u8 key[32]) {
    static struct { bool set; char kind; u8 salt[SALT], key[32]; } last; // the chip is slow
    if (last.set && last.kind == kind && !memcmp(last.salt, salt, SALT)) { memcpy(key, last.key, 32); return TPM_OK; }
    Buf ikm = {0};
    if (kind == 'T') {
        u8 label[32], answer[32];
        Buf l = {0};
        buf_str(&l, APP_ID " secrets");
        buf_add(&l, salt, SALT);
        sha256(l.p, l.n, label);
        buf_free(&l);
        TpmAnswer a = tpm_derive(label, answer);
        if (a != TPM_OK) return a;
        buf_add(&ikm, answer, 32);
        wipe(answer, 32);
    }
    // machine-id(5) asks that the id itself is never used or shown, only something derived from it
    read_file("/etc/machine-id", &ikm);
    buf_fmt(&ikm, "|%u", (unsigned)getuid());
    u8 prk[32];
    static const char info[] = APP_ID " secrets 1";
    hkdf_extract(256, salt, SALT, ikm.p, ikm.n, prk);
    hkdf_expand(256, prk, info, sizeof info - 1, key, 32);
    wipe(prk, 32);
    buf_wipe(&ikm);
    last.set = true;
    last.kind = kind;
    memcpy(last.salt, salt, SALT);
    memcpy(last.key, key, 32);
    return TPM_OK;
}
static bool file_exists(void) {
    char path[1100];
    struct stat st;
    store_path(path, "store");
    return !lstat(path, &st) && S_ISREG(st.st_mode) && st.st_size > 0;
}
static FileState file_load(Buf *text, u8 *head) { // head: HEAD + SALT bytes, to be kept when writing
    char path[1100];
    struct stat st;
    store_path(path, "store");
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        if (errno == ENOENT) return FILE_NONE;
        because(say("The file with the passwords cannot be read: %s."), strerror(errno));
        return FILE_LATER;
    }
    Buf f = {0};
    bool ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size <= MAX_STORE;
    if (ok && st.st_mode & 077) fchmod(fd, 0600);
    if (ok && !st.st_size) { close(fd); return FILE_NONE; }
    char part[4096];
    ssize_t n = 0;
    while (ok && f.n <= MAX_STORE && (n = read(fd, part, sizeof part)) > 0) buf_add(&f, part, (size_t)n);
    close(fd);
    if (n < 0) {
        buf_free(&f);
        because("%s", say("The file with the passwords cannot be read just now."));
        return FILE_LATER;
    }
    const u8 *p = (const u8 *)f.p;
    u8 key[32];
    ok = ok && f.n >= FRONT && !memcmp(p, "FOSTASEC\1", 9) && (p[9] == 'T' || p[9] == 'M');
    TpmAnswer got = ok ? machine_key((char)p[9], p + HEAD, key) : TPM_NONE;
    ok = got == TPM_OK;
    if (ok) {
        size_t len = f.n - FRONT;
        u8 *plain = xmalloc(len);
        ok = chapoly_open(key, p + HEAD + SALT, p, HEAD + SALT, p + FRONT, len, p + FRONT - TAG, plain);
        ok = ok && (!len || !plain[len - 1]);
        if (ok) buf_add(text, plain, len), memcpy(head, p, HEAD + SALT);
        wipe(plain, len);
        free(plain);
    }
    bool chip = f.n >= FRONT && !memcmp(p, "FOSTASEC\1T", 10);
    wipe(key, sizeof key);
    buf_free(&f);
    if (ok) return FILE_OPEN;
    if (chip && got == TPM_SILENT) {
        because("%s", say("The security chip of this computer does not answer. Try again in a moment."));
        return FILE_LATER;
    }
    if (chip && got == TPM_NONE) {
        because("%s", say("The passwords were sealed with a security chip that cannot be used now."));
        return FILE_NO_CHIP;
    }
    because("%s", say("The file with the passwords is damaged or comes from another computer."));
    return FILE_SHUT;
}
// Names in a folder, for certain. A file system that cannot do it with folders says so, and there it is as good as it gets
static bool names_sure(const char *dir) { return sync_path(dir) || errno == EINVAL || errno == ENOTSUP || errno == ENOSYS; }
static bool file_save(const Buf *text, u8 *head) {
    char path[1100];
    u8 key[32];
    store_path(path, "");
    if (!make_dirs(path) || chmod(path, 0700)) return false;
    store_path(path, "store");
    if (!text->n) {
        const bool gone = !unlink(path) || errno == ENOENT;
        const int no = errno;
        store_path(path, "");
        if (gone) names_sure(path); // or it is there again after a power cut, and what it says hides what the keyring has by now
        errno = no;
        return gone;
    }
    if (head[9] != 'T') { // new, or from when there was no chip
        memcpy(head, "FOSTASEC\1T", HEAD);
        random_bytes(head + HEAD, SALT);
    }
    if (machine_key('T', head + HEAD, key) != TPM_OK) {
        head[9] = 'M';
        machine_key('M', head + HEAD, key);
    }
    u8 *f = xmalloc(FRONT + text->n);
    memcpy(f, head, HEAD + SALT);
    random_bytes(f + HEAD + SALT, NONCE);
    chapoly_seal(key, f + HEAD + SALT, f, HEAD + SALT, (const u8 *)text->p, text->n, f + FRONT, f + FRONT - TAG);
    wipe(key, sizeof key);
    bool ok = write_file(path, f, FRONT + text->n, 0600);
    int no = errno;
    free(f);
    if (ok) { // its name as well, before anything is sealed with a key that lies in it: not every file system writes the two down in their order (565)
        store_path(path, "");
        ok = names_sure(path) && names_sure(dir_data());
        no = errno;
    }
    errno = no;
    return ok;
}
// The next entry in the opened text; the strings end within it, as it ends with a NUL
static bool next_entry(const Buf *t, size_t *at, const char *part[3]) {
    size_t p = *at;
    for (int i = 0; i < 3; i++) {
        if (p >= t->n) return false;
        part[i] = t->p + p;
        p += strlen(part[i]) + 1;
    }
    *at = p;
    return true;
}
static char *file_get(const char *account, const char *kind, FileState *state) {
    Buf t = {0};
    u8 head[HEAD + SALT] = {0};
    char *found = NULL;
    const char *e[3];
    *state = file_load(&t, head);
    for (size_t at = 0; !found && next_entry(&t, &at, e);)
        if (!strcmp(e[0], account) && !strcmp(e[1], kind)) found = xstrdup(e[2]);
    buf_wipe(&t);
    return found;
}
static void set_aside(void) { // what cannot be read is kept, whatever is there already
    char path[1100], to[1100], name[32];
    store_path(path, "store");
    for (int i = 0; i < 100; i++) {
        snprintf(name, sizeof name, i ? "store.unreadable.%d" : "store.unreadable", i);
        store_path(to, name);
        if (!link(path, to)) break;
        if (errno != EEXIST) { rename(path, to); return; }
    }
    unlink(path);
}
static int file_lock(const char *name) {
    char path[1100];
    store_path(path, "");
    if (!make_dirs(path)) return -1;
    store_path(path, name);
    int guard = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (guard >= 0) flock(guard, LOCK_EX); // another process of ours, with a mailto link or so
    return guard;
}
static bool file_put(const char *account, const char *kind, const char *value) { // value NULL: delete
    if (!value && !file_exists()) return true;
    int guard = file_lock("lock");
    Buf t = {0}, out = {0};
    u8 head[HEAD + SALT] = {0};
    FileState s = file_load(&t, head);
    bool gone = s == FILE_SHUT || s == FILE_NO_CHIP, ok = s != FILE_LATER && (value || !gone);
    if (gone && value) set_aside();
    const char *e[3];
    bool had = false;
    for (size_t at = 0; next_entry(&t, &at, e);) {
        if (!strcmp(e[0], account) && !strcmp(e[1], kind)) had = true;
        else for (int i = 0; i < 3; i++) buf_add(&out, e[i], strlen(e[i]) + 1);
    }
    if (value) {
        const char *add[3] = {account, kind, value};
        for (int i = 0; i < 3; i++) buf_add(&out, add[i], strlen(add[i]) + 1);
    }
    if (ok && (value || had)) {
        ok = file_save(&out, head);
        int no = errno;
        if (ok) why[0] = 0;
        else because(say("The file with the passwords could not be written: %s."), strerror(no)), full = no == ENOSPC || no == EDQUOT;
    }
    buf_wipe(&t);
    buf_wipe(&out);
    if (guard >= 0) close(guard);
    return ok;
}

// ── Where each one lies ─────────────────────────────────────────
// A keyring may start after us, or not be started today, and then looks as if there
// had never been one. So we remember, without the secrets, which ones were put into a
// keyring or seen in one: <data>/secrets/where, a line with a random salt, then for
// each a hash of its name and the collection it was in. No names in the clear.
// When it is there and cannot be read just now (unread), that is not "nothing": a key would count as lost, and a new list have one line (649)
typedef struct { Buf text; char salt[33]; bool unread; } Where;

static void where_load(Where *w) {
    char path[1100];
    struct stat st;
    *w = (Where){0};
    store_path(path, "where");
    if (lstat(path, &st)) { w->unread = errno != ENOENT; return; }
    if (!S_ISREG(st.st_mode) || st.st_size > 1 << 20) return;
    if (!read_file(path, &w->text)) { w->unread = errno != ENOENT; buf_free(&w->text); return; }
    if (sscanf(w->text.p ? w->text.p : "", "fosta-where 1 %32[0-9a-f]", w->salt) == 1 && strlen(w->salt) == 32) return;
    buf_free(&w->text);
    w->salt[0] = 0;
}
static void where_id(const Where *w, const char *account, const char *kind, char out[33]) {
    Buf b = {0};
    u8 h[32];
    buf_fmt(&b, "%s|%s", w->salt, account);
    buf_add(&b, "", 1);
    buf_str(&b, kind);
    sha256(b.p, b.n, h);
    for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
    buf_free(&b);
}
static char *line_after(const char *s) { return *(s = strchrnul(s, '\n')) ? (char *)s + 1 : (char *)s; }
static void where_unread(void) { because("%s", say("The list of what is in the keyring cannot be read just now. Try again in a moment.")); }
static char *where_get(const char *account, const char *kind, bool *unread) { // the collection it was last in, or NULL
    Where w;
    char id[33], *found = NULL;
    where_load(&w);
    *unread = w.unread;
    where_id(&w, account, kind, id);
    for (const char *s = w.text.p ? line_after(w.text.p) : ""; *s && !found; s = line_after(s))
        if (!strncmp(s, id, 32) && s[32] == ' ') found = xstrndup(s + 33, strcspn(s + 33, "\n"));
    buf_free(&w.text);
    return found;
}
static bool where_any(void) { // this computer has a keyring with something of ours, whether it runs or not
    Where w;
    where_load(&w);
    bool any = w.unread || (w.text.p && *line_after(w.text.p));
    buf_free(&w.text);
    return any;
}
static void where_put(const char *account, const char *kind, const char *collection) { // NULL: no longer in any
    bool unread;
    char *was = where_get(account, kind, &unread), id[33], path[1100];
    bool same = str_eq(was, collection);
    free(was);
    if (same && !unread) return;
    int guard = file_lock("where.lock");
    Where w;
    Buf out = {0};
    where_load(&w);
    if (w.unread) {
        log_msg("secrets: cannot read where they are, so nothing is written over it");
        if (guard >= 0) close(guard);
        return;
    }
    if (!w.salt[0]) {
        u8 r[16];
        random_bytes(r, sizeof r);
        for (int i = 0; i < 16; i++) snprintf(w.salt + 2 * i, 3, "%02x", r[i]);
    }
    where_id(&w, account, kind, id);
    buf_fmt(&out, "fosta-where 1 %s\n", w.salt);
    for (const char *s = w.text.p ? line_after(w.text.p) : ""; *s; s = line_after(s))
        if (strncmp(s, id, 32)) buf_add(&out, s, (size_t)(line_after(s) - s));
    if (collection) buf_fmt(&out, "%s %s\n", id, collection);
    store_path(path, "where");
    if (!write_file(path, out.p, out.n, 0600)) log_msg("secrets: cannot remember where one is: %s", strerror(errno));
    buf_free(&w.text);
    buf_free(&out);
    if (guard >= 0) close(guard);
}
static void not_running(void) {
    Where w;
    where_load(&w);
    buf_free(&w.text);
    if (w.unread) { where_unread(); return; }
    because("%s", say("Your passwords are in a keyring that is not running. Start it, then try again."));
}

// ── The service ─────────────────────────────────────────────────
#define SERVICE "org.freedesktop.secrets"
#define ROOT "/org/freedesktop/secrets"
#define S_(name) "org.freedesktop.Secret." name

// A connection and session for one operation: it needs no upkeep, and a service that restarts leaves nothing stale behind
typedef struct {
    Conn *c;
    char *session;
    bool sealed;       // with the key, not in the clear
    u8 key[16];
    bool silent;       // the last call got no answer at all
    char *prompt;      // waited for
    Msg *completed;
} Svc;

static void aside(Msg *m, void *user) {
    Svc *s = user;
    if (s->prompt && !s->completed && m->type == MSG_SIGNAL && str_eq(m->path, s->prompt) && str_eq(m->iface, S_("Prompt")) &&
        str_eq(m->member, "Completed") && !strcmp(m->sig, "bv")) s->completed = m;
    else msg_free(m);
}
static Msg *ask(Svc *s, Msg *m) { // the answer, or NULL after any error, with the reason noted
    m->flags |= MSG_MAY_ASK;
    char member[64];
    snprintf(member, sizeof member, "%s", m->member);
    Msg *r = conn_call(s->c, m, 15, aside, s);
    if (r && r->type == MSG_RETURN) return r;
    log_msg("secrets: %s: %s", member, r ? r->error : "no answer");
    s->silent = !r;
    if (r) {
        const char *text = "";
        Rd rd = msg_read(r);
        if (rd_type(&rd) == 's') rd_get(&rd, "s", &text);
        because(say("The keyring refused: %s"), *text ? text : r->error);
    } else because("%s", say("The keyring does not answer."));
    msg_free(r);
    return NULL;
}
static Msg *to_driver(const char *member) { return msg_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", member); }

static bool prompt(Svc *s, const char *path) { // "/": there is nothing to ask
    if (!strcmp(path, "/")) return true;
    Msg *m = to_driver("AddMatch"), *r;
    char rule[600];
    snprintf(rule, sizeof rule, "type='signal',sender='" SERVICE "',interface='" S_("Prompt") "',member='Completed',path='%s'", path);
    msg_put(m, "s", rule);
    s->prompt = xstrdup(path);
    bool ok = (r = ask(s, m)) != NULL;
    msg_free(r);
    if (ok) {
        m = msg_call(SERVICE, path, S_("Prompt"), "Prompt");
        msg_put(m, "s", "");
        ok = (r = ask(s, m)) != NULL;
    } else r = NULL;
    for (double until = now_s() + 120; ok && !s->completed;) {
        for (Msg *x; (x = conn_next(s->c));) aside(x, s);
        if (s->completed) break;
        if (s->c->broken || !conn_wait(s->c, POLLIN, until)) ok = false;
        else conn_fill(s->c);
    }
    bool dismissed = true;
    if (ok && str_eq(s->completed->sender, r->sender)) {
        Rd rd = msg_read(s->completed);
        rd_get(&rd, "b", &dismissed);
    }
    msg_free(r);
    msg_free(s->completed);
    free(s->prompt);
    s->completed = NULL;
    s->prompt = NULL;
    if (!ok || dismissed) because("%s", say("The keyring is locked and was not unlocked."));
    return ok && !dismissed;
}

// Running, or the bus can start it: 1, not: 0, no telling: -1
static int service_there(Svc *s) {
    Msg *m = to_driver("NameHasOwner"), *r;
    bool yes = false;
    msg_put(m, "s", SERVICE);
    if (!(r = ask(s, m))) return -1;
    Rd rd = msg_read(r), list;
    rd_get(&rd, "b", &yes);
    msg_free(r);
    if (yes) return 1;
    if (!(r = ask(s, to_driver("ListActivatableNames")))) return -1;
    rd = msg_read(r);
    if (rd_into(&rd, &list))
        for (const char *n; !yes && rd_more(&list) && rd_get(&list, "s", &n);) yes = !strcmp(n, SERVICE);
    msg_free(r);
    return yes;
}
static void svc_close(Svc *s) {
    conn_close(s->c); // ends the session too
    free(s->session);
    wipe(s->key, sizeof s->key);
    *s = (Svc){0};
}
static bool open_session(Svc *s) {
    u8 mine[128], public[128];
    dh_start(mine, public);
    Msg *m = msg_call(SERVICE, ROOT, S_("Service"), "OpenSession");
    msg_put(m, "sv", "dh-ietf1024-sha256-aes128-cbc-pkcs7", "ay", public, sizeof public);
    Msg *r = ask(s, m);
    const char *path = NULL;
    if (r) {
        Rd rd = msg_read(r), v;
        const u8 *peer;
        size_t n;
        s->sealed = rd_into(&rd, &v) && rd_bytes(&v, &peer, &n) && dh_finish(s->key, mine, peer, n) && rd_get(&rd, "o", &path);
        if (s->sealed) s->session = xstrdup(path);
        msg_free(r);
    }
    wipe(mine, sizeof mine);
    if (s->sealed) return true;
    if (s->silent) return false; // asking again would only take as long again
    // In the clear: only the bus daemon and the service see it, as with any other message
    m = msg_call(SERVICE, ROOT, S_("Service"), "OpenSession");
    msg_put(m, "sv", "plain", "s", "");
    if (!(r = ask(s, m))) return false;
    Rd rd = msg_read(r);
    if (rd_skip(&rd) && rd_get(&rd, "o", &path)) s->session = xstrdup(path);
    msg_free(r);
    if (!s->session) because("%s", say("The keyring gave an answer that makes no sense."));
    return s->session != NULL;
}
typedef enum { SVC_NONE, SVC_OPEN, SVC_FAILED } SvcState; // none: there is no such service
static SvcState svc_reach(Svc *s) { // connected, no session yet
    *s = (Svc){0};
    if (dirs_here()) return SVC_NONE; // the demo: what is kept in it lies in its own folder, and goes with that
    char *address = dbus_session_address();
    s->c = address ? conn_open(address, 2) : NULL;
    int there = s->c ? service_there(s) : address && dbus_there(address) ? -1 : 0;
    free(address);
    if (there > 0) return SVC_OPEN;
    if (there < 0 && !s->c) because("%s", say("The session bus does not answer, so the keyring cannot be asked."));
    if (s->c) svc_close(s);
    return there ? SVC_FAILED : SVC_NONE;
}
static SvcState svc_open(Svc *s) {
    SvcState r = svc_reach(s);
    if (r != SVC_OPEN || open_session(s)) return r;
    svc_close(s);
    return SVC_FAILED;
}

static void put_pair(Msg *m, const char *k, const char *v) {
    msg_open_struct(m, NULL);
    msg_put(m, "ss", k, v);
    msg_close(m);
}
static void put_attributes(Msg *m, const char *account, const char *kind) {
    msg_open_array(m, "{ss}");
    put_pair(m, "xdg:schema", APP_ID);
    put_pair(m, "account", account);
    put_pair(m, "kind", kind);
    msg_close(m);
}
static bool unlock(Svc *s, const char *path) {
    Msg *m = msg_call(SERVICE, ROOT, S_("Service"), "Unlock");
    msg_open_array(m, "o");
    msg_put(m, "o", path);
    msg_close(m);
    Msg *r = ask(s, m);
    if (!r) return false;
    Rd rd = msg_read(r);
    const char *p;
    bool ok = rd_skip(&rd) && rd_get(&rd, "o", &p) && prompt(s, p);
    msg_free(r);
    return ok;
}
// The paths of our items, those of locked ones after a separate unlock (if we may ask). n: how many, -1: no telling.
// shut: how many stayed locked
static char **find(Svc *s, const char *account, const char *kind, bool may_ask, int *n, int *shut) {
    Vec(char *) out = {0};
    Msg *m = msg_call(SERVICE, ROOT, S_("Service"), "SearchItems");
    put_attributes(m, account, kind);
    Msg *r = ask(s, m);
    *shut = 0;
    *n = -1;
    if (!r) return NULL;
    Rd rd = msg_read(r), list;
    const char *p;
    for (int locked = 0; locked < 2 && rd_into(&rd, &list); locked++)
        while (rd_more(&list) && rd_get(&list, "o", &p) && out.n + *shut < 100) {
            if (!locked || (may_ask && unlock(s, p))) vec_push(&out, xstrdup(p));
            else ++*shut;
        }
    msg_free(r);
    *n = out.n;
    return out.v;
}
static void free_list(char **v, int n) {
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}
static char *read_secret(Svc *s, const Msg *r) { // (oayays): session, iv, value, type
    Rd rd = msg_read(r), t;
    const u8 *iv, *v;
    size_t in, vn;
    Buf b = {0};
    if (!rd_into(&rd, &t) || !rd_get(&t, "o", NULL) || !rd_bytes(&t, &iv, &in) || !rd_bytes(&t, &v, &vn)) return NULL;
    if (!s->sealed) buf_add(&b, v, vn);
    else if (in != 16 || !cbc_open(s->key, iv, v, vn, &b)) return NULL;
    char *out = b.n && memchr(b.p, 0, b.n) ? NULL : xstrndup(b.p, b.n);
    buf_wipe(&b);
    return out;
}
typedef enum { COLL_GONE, COLL_LOCKED, COLL_OPEN } Coll; // gone: not in this keyring, or not just now
static Coll collection_state(Svc *s, const char *path) {
    Msg *m = msg_call(SERVICE, path, "org.freedesktop.DBus.Properties", "Get");
    msg_put(m, "ss", S_("Collection"), "Locked");
    Msg *r = ask(s, m);
    bool locked;
    Rd rd = r ? msg_read(r) : (Rd){0}, v;
    Coll c = r && rd_into(&rd, &v) && rd_get(&v, "b", &locked) ? locked ? COLL_LOCKED : COLL_OPEN : COLL_GONE;
    msg_free(r);
    return c;
}
// Like find, but remembers: one that was in a keyring is only absent when its collection is open and does not have it.
// KeePassXC does not name the items of a locked database at all. ABSENT, READ (there are some), LATER
static char **seek(Svc *s, const char *account, const char *kind, int *n, SecretStatus *status) {
    int shut;
    bool unread;
    char **items = find(s, account, kind, true, n, &shut), *known = where_get(account, kind, &unread);
    if (!*n && !shut && unread) shut++, where_unread();
    if (!*n && !shut && known) {
        Coll c = collection_state(s, known);
        if (c == COLL_GONE) because("%s", say("The keyring that is running does not have it. Open the one with your passwords, then try again."));
        if (c == COLL_OPEN || (c == COLL_LOCKED && unlock(s, known))) {
            usleep(500000); // it may just have been opened and not have named everything yet
            free(items);
            items = find(s, account, kind, true, n, &shut);
            if (!*n && !shut && c == COLL_OPEN) where_put(account, kind, NULL); // taken out by hand
            else if (!*n) shut++, because("%s", say("The keyring has only just been opened. Try again in a moment."));
        } else shut++;
    }
    free(known);
    *status = *n > 0 ? SECRET_READ : *n || shut ? SECRET_LATER : SECRET_ABSENT;
    return items;
}
static void seen_in(const char *account, const char *kind, const char *item) {
    char *collection = xstrdup(item), *slash = strrchr(collection, '/');
    if (slash && slash > collection) *slash = 0;
    where_put(account, kind, collection);
    free(collection);
}
static char *svc_get(Svc *s, const char *account, const char *kind, SecretStatus *status) {
    int n;
    char **items = seek(s, account, kind, &n, status), *out = NULL;
    for (int i = 0; i < n && !out; i++) {
        Msg *m = msg_call(SERVICE, items[i], S_("Item"), "GetSecret");
        msg_put(m, "o", s->session);
        Msg *r = ask(s, m);
        if (r && !strcmp(r->sig, "(oayays)")) out = read_secret(s, r);
        if (r && !out) because("%s", say("The keyring gave an answer that makes no sense."));
        if (out) seen_in(account, kind, items[i]);
        msg_free(r);
    }
    if (n > 0 && !out) *status = SECRET_LATER;
    free_list(items, MAX(n, 0));
    return out;
}
static bool svc_del(Svc *s, const char *account, const char *kind) {
    int n;
    SecretStatus is;
    char **items = seek(s, account, kind, &n, &is);
    bool ok = is != SECRET_LATER;
    for (int i = 0; i < n; i++) {
        Msg *r = ask(s, msg_call(SERVICE, items[i], S_("Item"), "Delete"));
        Rd rd = r ? msg_read(r) : (Rd){0};
        const char *p;
        ok &= r && rd_get(&rd, "o", &p) && prompt(s, p);
        msg_free(r);
    }
    free_list(items, MAX(n, 0));
    if (ok) where_put(account, kind, NULL);
    return ok;
}
static char *default_collection(Svc *s) {
    for (int tries = 0; tries < 2; tries++) {
        Msg *m = msg_call(SERVICE, ROOT, S_("Service"), "ReadAlias");
        msg_put(m, "s", "default");
        Msg *r = ask(s, m);
        const char *p = "/";
        Rd rd = r ? msg_read(r) : (Rd){0};
        char *path = r && rd_get(&rd, "o", &p) && strcmp(p, "/") ? xstrdup(p) : NULL;
        msg_free(r);
        if (path || tries) return path;
        // A new desktop user has none yet
        m = msg_call(SERVICE, ROOT, S_("Service"), "CreateCollection");
        msg_open_array(m, "{sv}");
        msg_open_struct(m, NULL);
        msg_put(m, "sv", S_("Collection.Label"), "s", "Default keyring");
        msg_close(m);
        msg_close(m);
        msg_put(m, "s", "default");
        if (!(r = ask(s, m))) return NULL;
        rd = msg_read(r);
        bool ok = rd_get(&rd, "oo", NULL, &p) && prompt(s, p);
        msg_free(r);
        if (!ok) return NULL;
    }
    return NULL;
}
static bool svc_set(Svc *s, const char *account, const char *kind, const char *value) {
    bool unread;
    char *collection = where_get(account, kind, &unread), label[300]; // where it is already, or there would be two
    if (unread) { where_unread(); return false; }
    if (collection && collection_state(s, collection) == COLL_GONE) free(collection), collection = NULL;
    if (!collection) collection = default_collection(s);
    if (!collection) return false;
    bool ok = collection_state(s, collection) != COLL_LOCKED || unlock(s, collection);
    if (ok) {
        Msg *m = msg_call(SERVICE, collection, S_("Collection"), "CreateItem");
        snprintf(label, sizeof label, APP_NAME ": %s (%s)", account, kind);
        msg_open_array(m, "{sv}");
        msg_open_struct(m, NULL);
        msg_put(m, "sv", S_("Item.Label"), "s", label);
        msg_close(m);
        msg_open_struct(m, NULL);
        msg_put(m, "s", S_("Item.Attributes"));
        msg_open_variant(m, "a{ss}");
        put_attributes(m, account, kind);
        msg_close(m);
        msg_close(m);
        msg_close(m);
        u8 iv[16];
        Buf v = {0};
        random_bytes(iv, sizeof iv);
        if (s->sealed) cbc_seal(s->key, iv, value, strlen(value), &v);
        else buf_add(&v, value, strlen(value));
        msg_put(m, "(oayays)b", s->session, iv, s->sealed ? sizeof iv : 0, v.p, v.n, "text/plain; charset=utf8", true);
        buf_wipe(&v);
        Msg *r = ask(s, m);
        Rd rd = r ? msg_read(r) : (Rd){0};
        const char *p;
        ok = r && rd_get(&rd, "oo", NULL, &p) && prompt(s, p);
        msg_free(r);
        if (ok) where_put(account, kind, collection);
    }
    free(collection);
    return ok;
}

// ── The calls ───────────────────────────────────────────────────
static void begin(void) {
    pthread_mutex_lock(&lock);
    why[0] = 0;
}
static void end(bool ok) {
    if (ok) why[0] = 0;
    pthread_mutex_unlock(&lock);
}
SecretStore secret_store(void) {
    begin();
    Svc s;
    SvcState there = svc_reach(&s);
    if (there == SVC_OPEN) svc_close(&s);
    SecretStore r = there == SVC_OPEN ? SECRET_SERVICE : there == SVC_FAILED || where_any() ? SECRET_UNKNOWN : SECRET_FILE;
    if (there == SVC_NONE && r == SECRET_UNKNOWN) not_running();
    end(r != SECRET_UNKNOWN);
    return r;
}
bool secret_set(const char *account, const char *kind, const char *value) {
    begin();
    Svc s;
    FileState f;
    bool ok = false;
    SvcState there = svc_open(&s);
    if (there == SVC_NONE) {
        // Beside others that wait in a keyring it would be a silent step down, unless it is in the file already
        char *old = where_any() ? file_get(account, kind, &f) : NULL;
        if (!where_any() || old) ok = file_put(account, kind, value);
        else not_running();
        wipe_free(old);
    } else if (there == SVC_OPEN) {
        // One that is in the file as well would hide the new one. If that cannot be told now, nothing is changed
        char *old = file_get(account, kind, &f);
        ok = f != FILE_LATER && svc_set(&s, account, kind, value) && (!old || file_put(account, kind, NULL));
        wipe_free(old);
        svc_close(&s);
    }
    end(ok);
    return ok;
}
char *secret_read(const char *account, const char *kind, SecretStatus *status) {
    begin();
    Svc s;
    FileState f;
    char *v = file_get(account, kind, &f);
    SecretStatus is = v ? SECRET_READ : SECRET_ABSENT;
    if (!v) {
        SvcState there = svc_open(&s);
        if (there == SVC_FAILED) is = SECRET_LATER;
        if (there == SVC_OPEN) {
            v = svc_get(&s, account, kind, &is);
            svc_close(&s);
        }
        if (there == SVC_NONE && where_any()) { // also for one that we know nothing of: it may be from before we took notes
            is = SECRET_LATER;
            not_running();
        }
        if (is == SECRET_ABSENT && f != FILE_NONE && f != FILE_OPEN) is = f == FILE_SHUT ? SECRET_LOST : SECRET_LATER;
    }
    if (status) *status = is;
    end(is == SECRET_READ || is == SECRET_ABSENT);
    return v;
}
char *secret_get(const char *account, const char *kind) { return secret_read(account, kind, NULL); }
void secret_del(const char *account, const char *kind) {
    begin();
    Svc s;
    bool ok = file_put(account, kind, NULL);
    SvcState there = svc_open(&s);
    ok = ok && there != SVC_FAILED;
    bool unread = false;
    char *known = there == SVC_NONE ? where_get(account, kind, &unread) : NULL;
    if (known || unread) ok = false, not_running();
    free(known);
    if (there == SVC_OPEN) {
        ok = svc_del(&s, account, kind) && ok;
        svc_close(&s);
    }
    end(ok);
}
SecretStore secret_where(const char *account, const char *kind) {
    begin();
    Svc s;
    FileState f;
    char *v = file_get(account, kind, &f);
    SecretStore r = v ? SECRET_FILE : f == FILE_NO_CHIP || f == FILE_LATER ? SECRET_UNKNOWN : SECRET_NOWHERE;
    bool unread = false;
    char *known = v ? NULL : where_get(account, kind, &unread);
    if (known) r = SECRET_SERVICE;
    else if (!v) {
        SvcState there = svc_reach(&s);
        if (there == SVC_FAILED) r = SECRET_UNKNOWN;
        if (there == SVC_OPEN) {
            int n, shut;
            char **items = find(&s, account, kind, false, &n, &shut);
            free_list(items, MAX(n, 0));
            if (n > 0 || shut) r = SECRET_SERVICE;
            else if (n < 0) r = SECRET_UNKNOWN;
            svc_close(&s);
        }
        if (unread && r != SECRET_SERVICE) r = SECRET_UNKNOWN;
    }
    wipe_free(v);
    free(known);
    end(r != SECRET_UNKNOWN);
    return r;
}
bool secret_unlocked(void) {
    if (pthread_mutex_trylock(&lock)) return false;
    Svc s;
    SvcState there = svc_reach(&s);
    bool yes = there == SVC_NONE && !where_any();
    if (there == SVC_OPEN) {
        Msg *m = msg_call(SERVICE, ROOT, S_("Service"), "SearchItems");
        msg_open_array(m, "{ss}");
        put_pair(m, "xdg:schema", APP_ID);
        msg_close(m);
        Msg *r = ask(&s, m);
        Rd rd = r ? msg_read(r) : (Rd){0}, open, shut;
        yes = r && rd_into(&rd, &open) && rd_into(&rd, &shut) && !rd_more(&shut);
        msg_free(r);
        // Nor is a collection they were in locked; one that is gone may belong to another keyring, but not all of them
        Where w;
        bool any = false, seen = false;
        where_load(&w);
        yes &= !w.unread;
        for (char *l = w.text.p ? line_after(w.text.p) : ""; yes && *l; l = line_after(l)) {
            size_t n = strcspn(l, "\n");
            char *path = xstrndup(l + MIN(n, 32), n - MIN(n, 32) + (l[n] == '\n')); // " /path\n"
            if (!strstr(l + n, path)) { // each once, at its last line
                path[strcspn(path, "\n")] = 0;
                Coll c = *path && dbus_path_ok(path + 1) ? collection_state(&s, path + 1) : COLL_GONE;
                yes = c != COLL_LOCKED;
                any = true;
                seen |= c == COLL_OPEN;
            }
            free(path);
        }
        yes = yes && (seen || !any);
        buf_free(&w.text);
        svc_close(&s);
    }
    pthread_mutex_unlock(&lock);
    return yes;
}
void secret_without_keyring(void) {
    char path[1100];
    begin();
    store_path(path, "where");
    bool ok = !unlink(path) || errno == ENOENT;
    if (!ok) because(say("The file with the passwords could not be written: %s."), strerror(errno));
    end(ok);
}
SecretGuard secret_guard(void) {
    if (secret_store() != SECRET_FILE) return GUARD_KEYRING;
    begin();
    u8 head[HEAD], key[32], salt[SALT] = {0};
    char path[1100];
    store_path(path, "store");
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    // The file knows; without one yet, what the first save will use
    bool known = fd >= 0 && read(fd, head, sizeof head) == (ssize_t)sizeof head, chip = known ? head[9] == 'T' : machine_key('T', salt, key) == TPM_OK;
    if (fd >= 0) close(fd);
    wipe(key, sizeof key);
    end(true);
    return chip ? GUARD_CHIP : GUARD_DISK_ONLY;
}
bool secret_can_migrate(void) {
    begin();
    Svc s;
    bool yes = file_exists() && svc_reach(&s) == SVC_OPEN;
    if (yes) svc_close(&s);
    end(true);
    return yes;
}
bool secret_migrate(void) {
    begin();
    Svc s;
    Buf t = {0};
    u8 head[HEAD + SALT] = {0};
    const char *e[3];
    char path[1100];
    int guard = file_lock("lock");
    bool ok = file_load(&t, head) == FILE_OPEN;
    SvcState there = ok ? svc_open(&s) : SVC_FAILED;
    if (there == SVC_NONE) because("%s", say("There is no keyring to move them to."));
    ok = there == SVC_OPEN;
    if (ok) {
        for (size_t at = 0; ok && next_entry(&t, &at, e);) {
            SecretStatus is;
            ok = svc_set(&s, e[0], e[1], e[2]);
            char *back = ok ? svc_get(&s, e[0], e[1], &is) : NULL; // seen there before it goes here
            ok = ok && back && !strcmp(back, e[2]);
            wipe_free(back);
        }
        svc_close(&s);
        store_path(path, "store");
        if (ok && !unlink(path)) store_path(path, ""), names_sure(path); // as in file_save
    }
    buf_wipe(&t);
    if (guard >= 0) close(guard);
    end(ok);
    return ok;
}
