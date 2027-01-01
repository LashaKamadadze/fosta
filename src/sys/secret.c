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
static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP; // secret_hold: several calls of one thread, and nobody between them

// ── Why something failed ────────────────────────────────────────
static _Thread_local char why[400];
static _Thread_local bool full, shut_file; // the disk has no room; the file cannot be opened, now or ever
const char *secret_why(void) { return why; }
bool secret_full(void) { return full && *why; }
bool secret_file_shut(void) { return shut_file && *why; }
static void because(const char *fmt, ...) PRINTF(1, 2);
static void because(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    full = shut_file = false;
    log_msg("secrets: %s", why);
}

static void wipe_free(char *s) {
    if (s) wipe(s, strlen(s));
    free(s);
}

// ── The file ────────────────────────────────────────────────────
// "FOSTASEC", version 1, the kind of key; salt 16, nonce 12, tag 16; then the
// sealed text: account NUL kind NUL value NUL, and so on
enum { HEAD = 10, SALT = 16, NONCE = 12, TAG = 16, FRONT = HEAD + SALT + NONCE + TAG, MAX_STORE = 1 << 22 };
// Each of them is something else, and -Wswitch wants every switch to say what it does with each. Only NONE and OPEN are certain of what is not in there
typedef enum {
    FILE_NONE,    // there is none
    FILE_OPEN,
    FILE_LATER,   // it cannot be told just now: the disk, the chip or the machine's id does not answer
    FILE_NO_CHIP, // sealed with a chip that cannot be used: it may come back
    FILE_BROKEN,  // all was there to open it, and it does not open: damaged, or from another computer
} FileState;

static void store_path(char out[1100], const char *name) { snprintf(out, 1100, "%s/secrets%s%s", dir_data(), *name ? "/" : "", name); }

typedef enum { KEY_MADE, KEY_NO_CHIP, KEY_LATER } KeyAnswer; // later: why says what does not answer
static struct { bool set; char kind; u8 salt[SALT], key[32]; } last; // the chip is slow
static KeyAnswer machine_key(char kind, const u8 salt[SALT], u8 key[32]) {
    if (last.set && last.kind == kind && !memcmp(last.salt, salt, SALT)) { memcpy(key, last.key, 32); return KEY_MADE; }
    Buf ikm = {.secret = true};
    if (kind == 'T') {
        u8 label[32], answer[32];
        Buf l = {0};
        buf_str(&l, APP_ID " secrets");
        buf_add(&l, salt, SALT);
        sha256(l.p, l.n, label);
        buf_free(&l);
        switch (tpm_derive(label, answer)) {
        case TPM_NONE: return KEY_NO_CHIP;
        case TPM_SILENT: because("%s", say("The security chip of this computer does not answer. Try again in a moment.")); return KEY_LATER;
        case TPM_OK: break;
        }
        buf_add(&ikm, answer, 32);
        wipe(answer, 32);
    }
    // machine-id(5) asks that the id itself is never used or shown, only something derived from it. A computer may have none; one that cannot be read just now is not none:
    // with another key than the right one the file would look broken
    if (!read_file("/etc/machine-id", &ikm) && errno != ENOENT) {
        because(say("The file with the passwords cannot be read: %s."), strerror(errno));
        buf_free(&ikm);
        return KEY_LATER;
    }
    buf_fmt(&ikm, "|%u", (unsigned)getuid());
    u8 prk[32];
    static const char info[] = APP_ID " secrets 1";
    hkdf_extract(256, salt, SALT, ikm.p, ikm.n, prk);
    hkdf_expand(256, prk, info, sizeof info - 1, key, 32);
    wipe(prk, 32);
    buf_free(&ikm);
    last.set = true;
    last.kind = kind;
    memcpy(last.salt, salt, SALT);
    memcpy(last.key, key, 32);
    return KEY_MADE;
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
    char part[4096];
    ssize_t n = fstat(fd, &st);
    const bool good = !n && S_ISREG(st.st_mode) && st.st_size <= MAX_STORE;
    if (good && st.st_mode & 077) fchmod(fd, 0600);
    while (good && f.n <= MAX_STORE && (n = read(fd, part, sizeof part)) != 0) {
        if (n > 0) buf_add(&f, part, (size_t)n);
        else if (errno != EINTR) break;
    }
    close(fd);
    if (n < 0) {
        buf_free(&f);
        because("%s", say("The file with the passwords cannot be read just now."));
        return FILE_LATER;
    }
    const u8 *p = (const u8 *)f.p;
    u8 key[32];
    WIPE_AFTER(key);
    FileState is = FILE_BROKEN;
    if (good && f.n >= FRONT && !memcmp(p, "FOSTASEC\1", 9) && (p[9] == 'T' || p[9] == 'M')) switch (machine_key((char)p[9], p + HEAD, key)) {
    case KEY_LATER: is = FILE_LATER; break;
    case KEY_NO_CHIP: is = FILE_NO_CHIP; break;
    case KEY_MADE: {
        size_t len = f.n - FRONT;
        u8 *plain = xmalloc(len);
        if (chapoly_open(key, p + HEAD + SALT, p, HEAD + SALT, p + FRONT, len, p + FRONT - TAG, plain) && (!len || !plain[len - 1])) {
            buf_add(text, plain, len), memcpy(head, p, HEAD + SALT);
            is = FILE_OPEN;
        }
        wipe(plain, len);
        free(plain);
        break;
    }
    }
    buf_free(&f);
    switch (is) {
    case FILE_NONE: case FILE_OPEN: case FILE_LATER: break;
    case FILE_NO_CHIP: because("%s", say("The passwords were sealed with a security chip that cannot be used now.")), shut_file = true; break;
    case FILE_BROKEN: because("%s", say("The file with the passwords is damaged or comes from another computer.")), shut_file = true; break;
    }
    return is;
}
// Names in a folder, for certain. A file system that cannot do it with folders says so, and there it is as good as it gets
static bool names_sure(const char *dir) { return sync_path(dir) || errno == EINVAL || errno == ENOTSUP || errno == ENOSYS; }
static bool file_save(const Buf *text, u8 *head) { // errno 0: why has been said
    char path[1100];
    u8 key[32];
    store_path(path, "");
    if (!make_dirs(path) || chmod(path, 0700)) return false;
    store_path(path, "store");
    if (!text->n) {
        const bool gone = !unlink(path) || errno == ENOENT;
        const int no = errno;
        store_path(path, "");
        if (!gone) { errno = no; return false; }
        return names_sure(path); // or it may be there again after a power cut, with what was deleted
    }
    if (text->n > MAX_STORE - FRONT) { errno = EFBIG; return false; } // nobody would read it again (file_load)
    // New, or from when there was no chip: then now with it. One that is there and does not answer is no reason for a weaker lock in silence; what has the weaker one keeps it
    u8 fresh[HEAD + SALT] = "FOSTASEC\1T";
    random_bytes(fresh + HEAD, SALT);
    KeyAnswer got = machine_key('T', head[9] == 'T' ? head + HEAD : fresh + HEAD, key);
    if (got == KEY_MADE && head[9] != 'T') memcpy(head, fresh, sizeof fresh);
    if (got == KEY_NO_CHIP && !*head) memcpy(head, fresh, sizeof fresh), head[9] = 'M';
    if (got != KEY_MADE && head[9] == 'M') got = machine_key('M', head + HEAD, key);
    if (got != KEY_MADE) { errno = 0; return false; }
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
// Each has a number, in an entry behind it whose kind ends with this. It grows with every save, wherever that goes, so that of two copies nobody takes the older one
// for the newer (see decide). What has none is from before there were numbers, and older than all that have one
#define NUMBER "\1"
static bool number_of(const char *kind, const char *of) { const size_t n = strlen(of); return !strncmp(kind, of, n) && !strcmp(kind + n, NUMBER); }
typedef struct { bool there; char *value; i64 number; } Entry;
static void entry_free(Entry *e) { wipe_free(e->value); *e = (Entry){0}; }
static Entry entry_get(const Buf *t, const char *account, const char *kind) {
    Entry got = {0};
    const char *e[3];
    for (size_t at = 0; next_entry(t, &at, e);) {
        if (strcmp(e[0], account)) continue;
        if (!got.there && !strcmp(e[1], kind)) got.there = true, got.value = xstrdup(e[2]);
        else if (number_of(e[1], kind)) got.number = strtoll(e[2], NULL, 10);
    }
    return got;
}
static i64 entries_last(const Buf *t) { // the highest number in there
    i64 most = 0;
    const char *e[3];
    for (size_t at = 0; next_entry(t, &at, e);) if (str_ends(e[1], NUMBER)) most = MAX(most, strtoll(e[2], NULL, 10));
    return most;
}
// What cannot be opened is kept under another name, whatever is there already. Only when the person has said so (secret_begin_anew). One that is kept already is not kept twice
static bool copy_aside(const char *to, const Buf *b) { // only as a new file: whatever has this name by now is somebody's as well
    int fd = open(to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return false;
    size_t at = 0;
    for (ssize_t w; at < b->n && ((w = write(fd, b->p + at, b->n - at)) > 0 || (w < 0 && errno == EINTR));) at += w > 0 ? (size_t)w : 0;
    bool ok = at == b->n && !fsync(fd);
    int no = errno;
    if (close(fd) && ok) ok = false, no = errno;
    if (!ok) unlink(to), errno = no;
    return ok;
}
static bool set_aside(const char *what, char to[1100]) { // one of our files; to: its other name
    char path[1100], name[32];
    Buf old = {.secret = true}, kept = {.secret = true};
    store_path(path, what);
    bool ok = false, mine = false;
    int no = 0;
    if (!read_file(path, &old)) no = errno ? errno : EIO;
    for (int i = 0; !ok && !no; i++) {
        if (i) snprintf(name, sizeof name, "%.10s.unreadable.%d", what, i); else snprintf(name, sizeof name, "%.10s.unreadable", what);
        store_path(to, name);
        struct stat st;
        if (lstat(to, &st)) {
            if (errno == ENOENT) ok = mine = !link(path, to) || (errno != EEXIST && copy_aside(to, &old)); // not every file system has links
            if (!ok && errno != EEXIST) no = errno ? errno : EIO; // else somebody was quicker: the next name
        }
        else if (S_ISREG(st.st_mode) && (size_t)st.st_size == old.n) kept.n = 0, ok = read_file(to, &kept) && kept.n == old.n && !memcmp(kept.p, old.p, old.n);
    }
    store_path(path, "");
    if (ok && !names_sure(path)) ok = false, no = errno;
    if (!ok && mine) unlink(to);
    buf_free(&old);
    buf_free(&kept);
    errno = no;
    return ok;
}
// Another process of ours, with a mailto link or so, does the same: it reads, changes and writes. Without the lock (-1) nobody writes, or one of the two takes back what the other has saved
static int file_lock(const char *name) {
    char path[1100];
    store_path(path, "");
    if (!make_dirs(path)) return -1;
    store_path(path, name);
    int guard = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600), r = -1;
    while (guard >= 0 && (r = flock(guard, LOCK_EX)) && errno == EINTR) {}
    if (guard < 0 || !r) return guard;
    const int no = errno;
    close(guard);
    errno = no;
    return -1;
}
static int held = -1, holds; // the lock of the store, once for this process: whoever has it may take it again. Under the lock of the calls
static bool store_hold(void) {
    if (!holds && (held = file_lock("lock")) < 0) return false;
    holds++;
    return true;
}
static void store_release(void) { if (!--holds) close(held), held = -1; }
static void unwritten(int no) { because(say("The file with the passwords could not be written: %s."), strerror(no)), full = no == ENOSPC || no == EDQUOT; }
// The file as it was opened (t, head), with this one in it, or without it (value NULL). Under the lock
static bool file_write(const Buf *t, u8 *head, const char *account, const char *kind, const char *value, i64 number) {
    Buf out = {.secret = true};
    const char *e[3];
    bool had = false;
    for (size_t at = 0; next_entry(t, &at, e);) {
        if (!strcmp(e[0], account) && (!strcmp(e[1], kind) || number_of(e[1], kind))) had = true;
        else for (int i = 0; i < 3; i++) buf_add(&out, e[i], strlen(e[i]) + 1);
    }
    if (value) {
        char its[300], digits[24];
        snprintf(its, sizeof its, "%s" NUMBER, kind);
        snprintf(digits, sizeof digits, "%lld", (long long)number);
        const char *add[6] = {account, kind, value, account, its, digits};
        for (int i = 0; i < 6; i++) buf_add(&out, add[i], strlen(add[i]) + 1);
    }
    errno = 0;
    const bool ok = (!value && !had) || file_save(&out, head);
    const int no = errno;
    if (!ok && no) unwritten(no);
    buf_free(&out);
    return ok;
}

// ── Where each one lies ─────────────────────────────────────────
// A keyring may start after us, or not be started today, and then looks as if there
// had never been one. So we remember, without the secrets, which ones were put into a
// keyring or seen in one: <data>/secrets/where, a line with a random salt, then for
// each a hash of its name and the collection it was in. No names in the clear.
// When it is there and cannot be read just now (unread), that is not "nothing": a key would count as lost, and a new list have one line (649)
//
// Beside it <data>/secrets/latest, of the same make: for each its number and the place of the last save that was said to be done: "f" the file, "r" the keyring, "x" it was
// deleted. A keyring has no room for a number of its own, and a file without its chip cannot be asked for the one in it
typedef struct { const char *name; Buf text; char salt[33]; bool unread, broken; } List; // broken: and waiting does not help
#define WHERE "where"
#define LATEST "latest"
static void list_load(List *w, const char *name) {
    char path[1100], form[60];
    struct stat st;
    *w = (List){.name = name};
    store_path(path, name);
    if (lstat(path, &st)) { w->unread = errno != ENOENT; return; }
    if (!S_ISREG(st.st_mode) || st.st_size > 1 << 20) { w->unread = w->broken = true; return; }
    if (!read_file(path, &w->text)) { w->unread = errno != ENOENT; buf_free(&w->text); return; }
    snprintf(form, sizeof form, "fosta-%s 1 %%32[0-9a-f]", name);
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wformat-nonliteral"
    const bool good = sscanf(w->text.p ? w->text.p : "", form, w->salt) == 1 && strlen(w->salt) == 32;
    #pragma GCC diagnostic pop
    if (good) return;
    buf_free(&w->text); // it is there and says nothing: whoever wrote it, it is not "none"
    w->salt[0] = 0;
    w->unread = w->broken = true;
}
static void line_id(const List *w, const char *account, const char *kind, char out[33]) {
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
static const char *lines_of(const List *w) { return w->text.p ? line_after(w->text.p) : ""; }
static void list_unread(void) {
    because("%s", say("The list of what is in the keyring cannot be read just now. Try again in a moment."));
    List a, b;
    list_load(&a, WHERE), list_load(&b, LATEST);
    shut_file = a.broken || b.broken;
    buf_free(&a.text), buf_free(&b.text);
}
static char *list_get(const List *w, const char *account, const char *kind) { // what its line says, or NULL
    char id[33];
    line_id(w, account, kind, id);
    for (const char *s = lines_of(w); *s; s = line_after(s))
        if (!strncmp(s, id, 32) && s[32] == ' ') return xstrndup(s + 33, strcspn(s + 33, "\n"));
    return NULL;
}
static bool list_put(const char *name, const char *account, const char *kind, const char *says) { // NULL: no line. Under the lock. false: why says so, and it is as before
    List w;
    Buf out = {0};
    char id[33], path[1100];
    list_load(&w, name);
    if (w.unread) { buf_free(&w.text); list_unread(); return false; }
    char *was = list_get(&w, account, kind);
    const bool same = str_eq(was, says) && !was == !says;
    free(was);
    if (same) { buf_free(&w.text); return true; }
    if (!w.salt[0]) {
        u8 r[16];
        random_bytes(r, sizeof r);
        for (int i = 0; i < 16; i++) snprintf(w.salt + 2 * i, 3, "%02x", r[i]);
    }
    line_id(&w, account, kind, id);
    buf_fmt(&out, "fosta-%s 1 %s\n", name, w.salt);
    for (const char *s = lines_of(&w); *s; s = line_after(s))
        if (strncmp(s, id, 32)) buf_add(&out, s, (size_t)(line_after(s) - s));
    if (says) buf_fmt(&out, "%s %s\n", id, says);
    store_path(path, name);
    bool ok = write_file(path, out.p, out.n, 0600);
    store_path(path, "");
    ok = ok && names_sure(path);
    if (!ok) unwritten(errno);
    buf_free(&w.text);
    buf_free(&out);
    return ok;
}
static char *where_get(const char *account, const char *kind, bool *unread) { // the collection it was last in, or NULL
    List w;
    list_load(&w, WHERE);
    *unread = w.unread;
    char *found = list_get(&w, account, kind);
    buf_free(&w.text);
    return found;
}
static bool where_any(void) { // this computer has a keyring with something of ours, whether it runs or not
    List w;
    list_load(&w, WHERE);
    bool any = w.unread || *lines_of(&w);
    buf_free(&w.text);
    return any;
}
static void not_running(void) {
    List w;
    list_load(&w, WHERE);
    buf_free(&w.text);
    if (w.unread) { list_unread(); return; }
    because("%s", say("Your passwords are in a keyring that is not running. Start it, then try again."));
}
typedef enum { NOTE_NONE, NOTE_FILE, NOTE_RING, NOTE_DELETED, NOTE_UNREAD } NoteSays;
typedef struct { NoteSays says; i64 number; } Last;
static Last last_get(const char *account, const char *kind) {
    List w;
    list_load(&w, LATEST);
    Last n = {w.unread ? NOTE_UNREAD : NOTE_NONE, 0};
    char *line = list_get(&w, account, kind), *end;
    if (line) {
        n.number = strtoll(line, &end, 10);
        n.says = !strcmp(end, " f") ? NOTE_FILE : !strcmp(end, " r") ? NOTE_RING : !strcmp(end, " x") ? NOTE_DELETED : NOTE_UNREAD;
    }
    if (n.says == NOTE_UNREAD) list_unread();
    free(line);
    buf_free(&w.text);
    return n;
}
static bool last_put(const char *account, const char *kind, char place, i64 number) {
    if (!number) return false;
    char line[40];
    snprintf(line, sizeof line, "%lld %c", (long long)number, place);
    return list_put(LATEST, account, kind, line);
}
static i64 next_number(const Buf *t) { // higher than every other one, also than those in a file that cannot be opened now: the notes have them, and it is older than now. 0: nobody can tell
    struct timespec clock;
    struct stat st;
    char path[1100];
    clock_gettime(CLOCK_REALTIME, &clock);
    i64 most = MAX((i64)clock.tv_sec * 1000 + clock.tv_nsec / 1000000, entries_last(t));
    store_path(path, "store");
    if (!lstat(path, &st)) most = MAX(most, (i64)st.st_mtim.tv_sec * 1000 + 999);
    List w;
    list_load(&w, LATEST);
    for (const char *s = lines_of(&w); *s; s = line_after(s)) if (strlen(s) > 33) most = MAX(most, strtoll(s + 33, NULL, 10));
    buf_free(&w.text);
    if (w.unread) list_unread();
    return w.unread ? 0 : most + 1;
}

// ── Which one counts ────────────────────────────────────────────
// All that is known of one secret, and from that the one answer. Nobody else decides this. Certain are only PLACE_FILE, PLACE_RING and PLACE_NOWHERE; "cannot be told" is
// never taken for "is not there", and a copy of which a newer one has been said to be saved is never given out
typedef enum { RING_NOT_ASKED, RING_NONE, RING_THERE, RING_NOT_THERE, RING_UNSURE } RingSays; // none: no keyring runs, nor can be started
typedef struct { FileState file; Entry entry; Last note; RingSays ring; bool ring_had; } Look; // ring_had: some keyring has, or had, something of ours
typedef enum { PLACE_FILE, PLACE_RING, PLACE_NOWHERE, PLACE_UNSURE, PLACE_ASK_RING } Place;
static Place decide(const Look *l) {
    bool may_be_in_file = false; // one that no note knows to be older than what the keyring has
    switch (l->note.says) {
    case NOTE_UNREAD: return PLACE_UNSURE;
    case NOTE_DELETED: return l->entry.there && l->entry.number > l->note.number ? PLACE_FILE : PLACE_NOWHERE;
    case NOTE_RING: break;
    case NOTE_NONE: case NOTE_FILE: may_be_in_file = true; break;
    }
    switch (l->file) {
    case FILE_NONE: break;
    case FILE_OPEN:
        if (l->entry.there && (may_be_in_file || l->entry.number > l->note.number)) return PLACE_FILE;
        break;
    case FILE_LATER: case FILE_NO_CHIP: case FILE_BROKEN:
        if (may_be_in_file) return PLACE_UNSURE;
        break;
    }
    switch (l->ring) {
    case RING_NOT_ASKED: return PLACE_ASK_RING;
    case RING_THERE: return PLACE_RING;
    case RING_NOT_THERE: return PLACE_NOWHERE;
    case RING_UNSURE: return PLACE_UNSURE;
    case RING_NONE: return l->note.says == NOTE_RING || l->ring_had ? PLACE_UNSURE : PLACE_NOWHERE;
    }
    return PLACE_UNSURE;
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
    char error[80];    // else the name of the error it got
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
    snprintf(s->error, sizeof s->error, "%s", r && r->error ? r->error : "");
    if (r) {
        const char *text = "";
        Rd rd = msg_read(r);
        if (rd_type(&rd) == 's') rd_get(&rd, "s", &text);
        because(say("The keyring refused: %s"), *text ? text : r->error);
    } else because("%s", say("The keyring does not answer."));
    msg_free(r);
    return NULL;
}
static void nonsense(void) { because("%s", say("The keyring gave an answer that makes no sense.")); }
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
    bool understood = rd_get(&rd, "b", &yes);
    msg_free(r);
    if (understood && yes) return 1;
    if (understood) {
        if (!(r = ask(s, to_driver("ListActivatableNames")))) return -1;
        rd = msg_read(r);
        understood = rd_into(&rd, &list);
        for (const char *n; !yes && understood && rd_more(&list);) yes = (understood = rd_get(&list, "s", &n)) && !strcmp(n, SERVICE);
        msg_free(r);
    }
    if (!understood) nonsense();
    return understood ? yes : -1;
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
    if (!s->session) nonsense();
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
    bool ok = ((rd_skip(&rd) && rd_get(&rd, "o", &p)) || (nonsense(), false)) && prompt(s, p);
    msg_free(r);
    return ok;
}
// The paths of our items, those of locked ones after a separate unlock (if we may ask). n: how many, -1: no telling, and why says it. An answer that is not understood to its
// end is no answer. shut: how many stayed locked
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
    bool whole = !strcmp(r->sig, "aoao");
    for (int locked = 0; locked < 2 && whole; locked++) {
        if (!(whole = rd_into(&rd, &list))) break;
        while (rd_more(&list) && (whole = rd_get(&list, "o", &p)) && out.n + *shut < 100) {
            if (!locked || (may_ask && unlock(s, p))) vec_push(&out, xstrdup(p));
            else ++*shut;
        }
    }
    msg_free(r);
    if (whole) { *n = out.n; return out.v; }
    nonsense();
    for (int i = 0; i < out.n; i++) free(out.v[i]);
    vec_free(&out);
    *shut = 0;
    return NULL;
}
static void free_list(char **v, int n) {
    for (int i = 0; i < n; i++) free(v[i]);
    free(v);
}
static char *read_secret(Svc *s, const Msg *r) { // (oayays): session, iv, value, type
    Rd rd = msg_read(r), t;
    const u8 *iv, *v;
    size_t in, vn;
    Buf b = {.secret = true};
    if (!rd_into(&rd, &t) || !rd_get(&t, "o", NULL) || !rd_bytes(&t, &iv, &in) || !rd_bytes(&t, &v, &vn)) return NULL;
    if (!s->sealed) buf_add(&b, v, vn);
    else if (in != 16 || !cbc_open(s->key, iv, v, vn, &b)) return NULL;
    char *out = b.n && memchr(b.p, 0, b.n) ? NULL : xstrndup(b.p, b.n);
    buf_free(&b);
    return out;
}
typedef enum { COLL_GONE, COLL_LOCKED, COLL_OPEN, COLL_UNSURE } Coll; // gone: this keyring says that it has no such collection
static Coll collection_state(Svc *s, const char *path) {
    Msg *m = msg_call(SERVICE, path, "org.freedesktop.DBus.Properties", "Get");
    msg_put(m, "ss", S_("Collection"), "Locked");
    Msg *r = ask(s, m);
    if (!r) {
        static const char *const none[] = {"org.freedesktop.DBus.Error.UnknownObject", "org.freedesktop.DBus.Error.UnknownMethod", "org.freedesktop.DBus.Error.UnknownInterface", S_("Error.NoSuchObject")};
        for (int i = 0; i < COUNT(none); i++) if (!strcmp(s->error, none[i])) return COLL_GONE;
        return COLL_UNSURE;
    }
    bool locked;
    Rd rd = msg_read(r), v;
    Coll c = rd_into(&rd, &v) && rd_get(&v, "b", &locked) ? locked ? COLL_LOCKED : COLL_OPEN : COLL_UNSURE;
    msg_free(r);
    if (c == COLL_UNSURE) nonsense();
    return c;
}
static bool lies_in(const char *item, const char *collection) { const size_t n = strlen(collection); return !strncmp(item, collection, n) && item[n] == '/'; }
// The items that count, where there are some (n > 0). One that we know to be in a certain collection is only absent when that is open and does not have it: another keyring may
// run today, and what it has under this name is older then. KeePassXC does not name the items of a locked database at all. Nothing is forgotten here: to read changes nothing
static RingSays seek(Svc *s, const char *account, const char *kind, char ***items, int *n) {
    int shut;
    bool unread;
    *items = find(s, account, kind, true, n, &shut);
    if (*n < 0) return RING_UNSURE;
    char *known = where_get(account, kind, &unread);
    RingSays says = *n ? RING_THERE : RING_NOT_THERE;
    bool elsewhere = false;
    if (unread) list_unread(), says = RING_UNSURE;
    else if (known) {
        for (int again = 0; again < 2; again++) {
            int k = 0;
            for (int i = 0; i < *n; i++) { char *p = (*items)[i]; if (lies_in(p, known)) (*items)[k++] = p; else elsewhere = true, free(p); }
            *n = k;
            if (k || again) break;
            const Coll c = collection_state(s, known);
            if (c == COLL_UNSURE || shut) { says = RING_UNSURE; break; }
            if (c == COLL_GONE || elsewhere) { says = RING_UNSURE; because("%s", say("The keyring that is running does not have it. Open the one with your passwords, then try again.")); break; }
            if (c == COLL_LOCKED && !unlock(s, known)) { says = RING_UNSURE; break; }
            usleep(500000); // it may just have been opened and not have named everything yet
            free_list(*items, *n);
            *items = find(s, account, kind, true, n, &shut);
            if (*n < 0) { free(known); return RING_UNSURE; }
            says = RING_NOT_THERE;
            if (c == COLL_LOCKED) says = RING_UNSURE, because("%s", say("The keyring has only just been opened. Try again in a moment."));
        }
        if (*n) says = RING_THERE;
    }
    if (!*n && shut) says = RING_UNSURE;
    free(known);
    return says;
}
static char *collection_of(const char *item) {
    char *collection = xstrdup(item), *slash = strrchr(collection, '/');
    if (slash && slash > collection) *slash = 0;
    return collection;
}
// value: if it is there. Where several are and nobody knows which one was last, that is not one
static char *item_value(Svc *s, const char *item) { // NULL: it cannot be read, and why
    Msg *m = msg_call(SERVICE, item, S_("Item"), "GetSecret");
    msg_put(m, "o", s->session);
    Msg *r = ask(s, m);
    char *v = r && !strcmp(r->sig, "(oayays)") ? read_secret(s, r) : NULL;
    if (r && !v) nonsense();
    msg_free(r);
    return v;
}
static RingSays svc_get(Svc *s, const char *account, const char *kind, char **value, char **collection) {
    int n;
    char **items;
    RingSays says = seek(s, account, kind, &items, &n);
    *value = NULL;
    for (int i = 0; says == RING_THERE && i < n; i++) {
        char *v = item_value(s, items[i]);
        if (!v) says = RING_UNSURE; // one of them cannot be read: perhaps the one that counts
        if (v && *value && strcmp(v, *value)) nonsense(), says = RING_UNSURE;
        if (v && !*value) { *value = v, v = NULL; if (collection) *collection = collection_of(items[i]); }
        wipe_free(v);
    }
    if (says != RING_THERE) wipe_free(*value), *value = NULL;
    free_list(items, MAX(n, 0));
    return says;
}
static bool item_delete(Svc *s, const char *item) {
    Msg *r = ask(s, msg_call(SERVICE, item, S_("Item"), "Delete"));
    Rd rd = r ? msg_read(r) : (Rd){0};
    const char *p;
    const bool ok = r && (rd_get(&rd, "o", &p) || (nonsense(), false)) && prompt(s, p);
    msg_free(r);
    return ok;
}
static bool svc_del(Svc *s, const char *account, const char *kind) { // false: it may still be there
    int n;
    char **items;
    bool ok = seek(s, account, kind, &items, &n) != RING_UNSURE;
    for (int i = 0; i < n; i++) {
        ok &= item_delete(s, items[i]);
    }
    free_list(items, MAX(n, 0));
    return ok && list_put(WHERE, account, kind, NULL);
}
static char *default_collection(Svc *s) {
    for (int tries = 0; tries < 2; tries++) {
        Msg *m = msg_call(SERVICE, ROOT, S_("Service"), "ReadAlias");
        msg_put(m, "s", "default");
        Msg *r = ask(s, m);
        const char *p = "/";
        Rd rd = r ? msg_read(r) : (Rd){0};
        if (!r) return NULL;
        const bool understood = rd_get(&rd, "o", &p);
        char *path = understood && strcmp(p, "/") ? xstrdup(p) : NULL;
        msg_free(r);
        if (!understood) nonsense();
        if (path || tries || !understood) return path;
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
        bool ok = (rd_get(&rd, "oo", NULL, &p) || (nonsense(), false)) && prompt(s, p);
        msg_free(r);
        if (!ok) return NULL;
    }
    return NULL;
}
// CreateItem replaces one item of the same attributes. Others in that collection, whoever has put them there, would stay beside it with another value, and then nobody could say
// which one counts. One that has the value now stays, the others go
static bool svc_only(Svc *s, const char *account, const char *kind, const char *value, const char *collection) {
    int n, shut, here = 0;
    char **items = find(s, account, kind, false, &n, &shut);
    bool ok = n >= 0, kept = false;
    for (int i = 0; i < n; i++) here += lies_in(items[i], collection);
    for (int i = 0; here > 1 && ok && i < n; i++) {
        if (!lies_in(items[i], collection)) continue;
        char *is = kept ? NULL : item_value(s, items[i]);
        const bool it = is && !strcmp(is, value);
        ok = kept || is;
        wipe_free(is);
        if (it) kept = true;
        else ok = ok && item_delete(s, items[i]);
    }
    if (ok && here > 1 && !kept) nonsense(), ok = false;
    free_list(items, MAX(n, 0));
    return ok;
}
static bool svc_set(Svc *s, const char *account, const char *kind, const char *value) {
    bool unread;
    char *collection = where_get(account, kind, &unread), label[300]; // where it is already, or there would be two
    if (unread) { list_unread(); return false; }
    Coll c = collection ? collection_state(s, collection) : COLL_GONE;
    if (c == COLL_GONE) {
        free(collection);
        if (!(collection = default_collection(s))) { if (!*why) nonsense(); return false; }
        c = collection_state(s, collection);
    }
    bool ok = c == COLL_OPEN || (c == COLL_LOCKED && unlock(s, collection));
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
        Buf v = {.secret = true};
        random_bytes(iv, sizeof iv);
        if (s->sealed) cbc_seal(s->key, iv, value, strlen(value), &v);
        else buf_add(&v, value, strlen(value));
        msg_put(m, "(oayays)b", s->session, iv, s->sealed ? sizeof iv : 0, v.p, v.n, "text/plain; charset=utf8", true);
        buf_free(&v);
        Msg *r = ask(s, m);
        Rd rd = r ? msg_read(r) : (Rd){0};
        const char *p;
        ok = r && (rd_get(&rd, "oo", NULL, &p) || (nonsense(), false)) && prompt(s, p);
        msg_free(r);
        ok = ok && list_put(WHERE, account, kind, collection) && svc_only(s, account, kind, value, collection);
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
bool secret_hold(void) {
    begin();
    if (store_hold()) return true;
    unwritten(errno);
    end(false);
    return false;
}
void secret_release(void) {
    store_release();
    pthread_mutex_unlock(&lock);
}
// All that there is to know, and what follows from it. The keyring is asked only if it matters, for it may ask the person. Whoever does not hold the lock may find another
// program in the middle of a change: that ends with the note, so everything is looked at again until the note is the same before and after
typedef struct { Look l; Place place; char *value; } Seen; // value: if the place is the file or the keyring
static void seen_free(Seen *w) { entry_free(&w->l.entry); wipe_free(w->value); *w = (Seen){0}; }
static bool same_last(Last a, Last b) { return a.says == b.says && a.number == b.number; }
static Seen look(const char *account, const char *kind) {
    Seen w = {0};
    for (int tries = 0; tries < 20; tries++) {
        seen_free(&w);
        why[0] = 0;
        w.l.note = last_get(account, kind);
        Buf t = {.secret = true};
        w.l.file = file_load(&t, (u8[HEAD + SALT]){0});
        if (w.l.file == FILE_OPEN) w.l.entry = entry_get(&t, account, kind);
        buf_free(&t);
        w.place = decide(&w.l);
        if (w.place == PLACE_ASK_RING) {
            Svc s;
            switch (svc_open(&s)) {
            case SVC_NONE: w.l.ring = RING_NONE; w.l.ring_had = where_any(); break;
            case SVC_FAILED: w.l.ring = RING_UNSURE; break;
            case SVC_OPEN:
                w.l.ring = svc_get(&s, account, kind, &w.value, NULL);
                svc_close(&s);
                break;
            }
            w.place = decide(&w.l);
            if (w.place == PLACE_UNSURE && w.l.ring == RING_NONE) not_running();
        } else if (w.place == PLACE_FILE) w.value = xstrdup(w.l.entry.value);
        if (same_last(w.l.note, last_get(account, kind))) break;
        w.place = PLACE_UNSURE;
        usleep(20000);
    }
    switch (w.place) {
    case PLACE_FILE: case PLACE_RING: case PLACE_NOWHERE: why[0] = 0; break;
    case PLACE_ASK_RING: w.place = PLACE_UNSURE; [[fallthrough]];
    case PLACE_UNSURE:
        wipe_free(w.value), w.value = NULL;
        if (!*why) because("%s", say("The file with the passwords cannot be read just now."));
        break;
    }
    return w;
}
CLEAN(char *, secret_read, BELOW_256K, (const char *account, const char *kind, SecretStatus *status), (account, kind, status)) {
    begin();
    Seen w = look(account, kind);
    SecretStatus is = SECRET_LATER;
    switch (w.place) {
    case PLACE_FILE: case PLACE_RING: is = SECRET_READ; break;
    case PLACE_NOWHERE: is = SECRET_ABSENT; break;
    case PLACE_UNSURE: case PLACE_ASK_RING: break;
    }
    char *v = w.value;
    w.value = NULL;
    seen_free(&w);
    if (status) *status = is;
    end(is != SECRET_LATER);
    return v;
}
char *secret_get(const char *account, const char *kind) { return secret_read(account, kind, NULL); }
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
// First the thing itself, then the note of it; only then it is said. Whoever is killed in between has said nothing, and then either of the two may count
CLEAN(bool, secret_set, BELOW_256K, (const char *account, const char *kind, const char *value), (account, kind, value)) {
    if (!secret_hold()) return false; // and nobody between what is read here and what is written
    Svc s;
    Buf t = {.secret = true};
    u8 head[HEAD + SALT] = {0};
    bool ok = false;
    const Last note = last_get(account, kind);
    if (note.says != NOTE_UNREAD) switch (svc_open(&s)) {
    case SVC_FAILED: break;
    case SVC_OPEN: { // whatever the file says, or does not say: this one has a higher number
        const FileState f = file_load(&t, head);
        const i64 number = next_number(&t);
        why[0] = 0;
        if (!number) list_unread();
        ok = number && svc_set(&s, account, kind, value) && last_put(account, kind, 'r', number);
        svc_close(&s);
        if (ok && f == FILE_OPEN && !file_write(&t, head, account, kind, NULL, 0)) log_msg("secrets: an older copy stays in the file"); // it counts no more
        break;
    }
    case SVC_NONE:
        switch (file_load(&t, head)) {
        case FILE_LATER: case FILE_NO_CHIP: case FILE_BROKEN: break; // it is the one that counts until it opens, or the person gives it up
        case FILE_NONE: case FILE_OPEN: {
            Entry old = entry_get(&t, account, kind);
            // Beside others that wait in a keyring it would be a silent step down, unless it is in the file already
            if (where_any() && !old.there) not_running();
            else {
                const i64 number = next_number(&t);
                ok = number && file_write(&t, head, account, kind, value, number) && last_put(account, kind, 'f', number);
            }
            entry_free(&old);
        }
        }
        break;
    }
    buf_free(&t);
    if (ok) why[0] = 0;
    secret_release();
    return ok;
}
CLEAN(bool, secret_make, BELOW_256K, (const char *account, const char *kind, const char *value, char **stands), (account, kind, value, stands)) {
    *stands = NULL;
    if (!secret_hold()) return false;
    SecretStatus is;
    char *key = secret_read(account, kind, &is), *back = NULL;
    switch (is) {
    case SECRET_READ: break; // it is saved once more: whoever has made it may have been killed before it was on the disk for certain (612)
    case SECRET_ABSENT: key = xstrdup(value); break;
    case SECRET_LATER: secret_release(); return false;
    }
    bool ok = secret_set(account, kind, key) && (back = secret_read(account, kind, &is)) && !strcmp(back, key);
    if (ok) *stands = back; else wipe_free(back);
    wipe_free(key);
    secret_release();
    return ok;
}
// That it is deleted is written down before anything is: an older copy must not come to light when the newest one has gone. The note goes when nothing is left, and the
// keyring has said so: one that was given up may come back with an old copy
CLEAN_VOID(secret_del, BELOW_256K, (const char *account, const char *kind), (account, kind)) {
    if (!secret_hold()) return;
    Svc s;
    Buf t = {.secret = true};
    u8 head[HEAD + SALT] = {0};
    char said[sizeof why] = "";
    bool all = true, shut = false, asked = false;
    #define NOT_ALL() do { if (all) snprintf(said, sizeof said, "%s", why), shut = shut_file; all = false; } while (0)
    const FileState f = file_load(&t, head);
    if (!last_put(account, kind, 'x', next_number(&t))) NOT_ALL();
    else {
        switch (f) {
        case FILE_NONE: break;
        case FILE_OPEN: if (!file_write(&t, head, account, kind, NULL, 0)) NOT_ALL(); break;
        case FILE_LATER: case FILE_NO_CHIP: case FILE_BROKEN: file_load(&t, head); NOT_ALL(); break; // it may be in there. Once more, for why
        }
        bool unread = false;
        char *known = NULL;
        switch (svc_open(&s)) {
        case SVC_FAILED: NOT_ALL(); break;
        case SVC_NONE:
            known = where_get(account, kind, &unread);
            if (known || unread) { not_running(); NOT_ALL(); }
            free(known);
            break;
        case SVC_OPEN:
            asked = true;
            if (!svc_del(&s, account, kind)) NOT_ALL();
            svc_close(&s);
            break;
        }
        if (all && asked && !list_put(LATEST, account, kind, NULL)) log_msg("secrets: the note that one is deleted stays"); // that is no harm
    }
    #undef NOT_ALL
    buf_free(&t);
    memcpy(why, said, sizeof why), shut_file = shut;
    secret_release();
}
// For whoever wants to know whether anything of it is left. Never asks to unlock
SecretStore secret_where(const char *account, const char *kind) {
    begin();
    Svc s;
    Buf t = {.secret = true};
    SecretStore at = SECRET_NOWHERE;
    bool unread = false;
    const Last note = last_get(account, kind);
    switch (file_load(&t, (u8[HEAD + SALT]){0})) {
    case FILE_NONE: break;
    case FILE_OPEN: {
        Entry e = entry_get(&t, account, kind);
        if (e.there && !(note.says == NOTE_RING && note.number >= e.number)) at = SECRET_FILE;
        entry_free(&e);
        break;
    }
    case FILE_LATER: case FILE_NO_CHIP: case FILE_BROKEN: at = SECRET_UNKNOWN; break;
    }
    buf_free(&t);
    char *known = at == SECRET_FILE ? NULL : where_get(account, kind, &unread);
    if (known) at = SECRET_SERVICE;
    else if (at != SECRET_FILE) switch (svc_reach(&s)) {
    case SVC_NONE: break;
    case SVC_FAILED: at = SECRET_UNKNOWN; break;
    case SVC_OPEN: {
        int n, shut;
        char **items = find(&s, account, kind, false, &n, &shut);
        free_list(items, MAX(n, 0));
        if (n > 0 || shut) at = SECRET_SERVICE;
        else if (n < 0) at = SECRET_UNKNOWN;
        svc_close(&s);
        break;
    }
    }
    if (unread && at == SECRET_NOWHERE) at = SECRET_UNKNOWN;
    free(known);
    end(at != SECRET_UNKNOWN);
    return at;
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
        List w;
        bool any = false, seen = false;
        list_load(&w, WHERE);
        yes &= !w.unread;
        for (const char *l = lines_of(&w); yes && *l; l = line_after(l)) {
            size_t n = strcspn(l, "\n");
            char *path = xstrndup(l + MIN(n, 32), n - MIN(n, 32) + (l[n] == '\n')); // " /path\n"
            if (!strstr(l + n, path)) { // each once, at its last line
                path[strcspn(path, "\n")] = 0;
                Coll c = *path && dbus_path_ok(path + 1) ? collection_state(&s, path + 1) : COLL_GONE;
                yes = c != COLL_LOCKED && c != COLL_UNSURE;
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
// What the newest ones of one place are ('f', 'r') counts as deleted from now on: an older copy somewhere else does not come back for them
static bool given_up(char place) {
    List w;
    char path[1100];
    const char line[] = {' ', place, '\n', 0};
    list_load(&w, LATEST);
    bool ok = !w.unread;
    if (!ok) list_unread();
    else if (w.salt[0] && strstr(w.text.p, line)) {
        for (char *p = w.text.p; (p = strstr(p, line)); p++) p[1] = 'x';
        store_path(path, LATEST);
        ok = write_file(path, w.text.p, w.text.n, 0600);
        store_path(path, "");
        ok = ok && names_sure(path);
        if (!ok) unwritten(errno);
    }
    buf_free(&w.text);
    return ok;
}
bool secret_keyring_gone(void) {
    begin();
    Svc s;
    const SvcState is = svc_reach(&s);
    if (is == SVC_OPEN) svc_close(&s);
    List w = {0};
    if (is == SVC_NONE) list_load(&w, WHERE);
    const bool gone = is == SVC_NONE && !w.unread && *lines_of(&w);
    buf_free(&w.text);
    end(true);
    return gone;
}
Anew secret_without_keyring(void) {
    if (!secret_hold()) return ANEW_FAILED;
    Svc s;
    Anew is = ANEW_FAILED;
    switch (svc_reach(&s)) {
    case SVC_FAILED: break;
    case SVC_OPEN: svc_close(&s); is = ANEW_NO_NEED; break; // it may have been started since the question was asked
    case SVC_NONE: {
        List w, latest;
        list_load(&w, WHERE), list_load(&latest, LATEST);
        if (w.unread || latest.unread) list_unread();
        else if (!*lines_of(&w)) is = ANEW_NO_NEED;
        else if (given_up('r')) {
            char path[1100], dir[1100];
            store_path(path, WHERE), store_path(dir, "");
            if (!unlink(path) && names_sure(dir)) is = ANEW_DONE;
            else { // not for certain: then both lists are as they were
                unwritten(errno);
                if (!write_file(path, w.text.p, w.text.n, 0600)) log_msg("secrets: the list of what the keyring has is gone");
            }
        }
        if (is == ANEW_FAILED && latest.salt[0]) {
            char path[1100], dir[1100];
            store_path(path, LATEST), store_path(dir, "");
            if (!write_file(path, latest.text.p, latest.text.n, 0600) || !names_sure(dir)) log_msg("secrets: the notes do not say any more what was in the keyring");
        }
        buf_free(&w.text), buf_free(&latest.text);
        break;
    }
    }
    if (is != ANEW_FAILED) why[0] = 0;
    secret_release();
    return is;
}
SecretGuard secret_guard(void) {
    if (secret_store() != SECRET_FILE) return GUARD_KEYRING;
    begin();
    u8 head[HEAD], key[32], salt[SALT] = {0};
    char path[1100];
    store_path(path, "store");
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    // The file knows; without one yet, what the first save will use
    bool known = fd >= 0 && read(fd, head, sizeof head) == (ssize_t)sizeof head, chip = known ? head[9] == 'T' : machine_key('T', salt, key) == KEY_MADE;
    if (fd >= 0) close(fd);
    wipe(key, sizeof key);
    end(true);
    return chip ? GUARD_CHIP : GUARD_DISK_ONLY;
}
bool secret_file_stuck(void) {
    begin();
    Buf t = {.secret = true};
    bool stuck = false;
    switch (file_load(&t, (u8[HEAD + SALT]){0})) {
    case FILE_NONE: case FILE_OPEN: case FILE_LATER: break;
    case FILE_NO_CHIP: case FILE_BROKEN: stuck = true; break;
    }
    buf_free(&t);
    List w[2];
    list_load(&w[0], WHERE), list_load(&w[1], LATEST);
    for (int i = 0; i < 2; i++) stuck |= w[i].broken, buf_free(&w[i].text);
    end(true);
    return stuck;
}
static Anew begin_with(const char *name) { // without this one of our files, which is kept under another name
    char path[1100], to[1100], dir[1100];
    store_path(path, name);
    store_path(dir, "");
    int no = 0;
    if (!set_aside(name, to)) no = errno ? errno : EIO;
    else if (unlink(path) || !names_sure(dir)) {
        no = errno; // not for certain: then it is as it was, and not half so. Also when it is said that it was not deleted, for it may be that it was
        if (!rename(to, path) && !access(path, F_OK)) unlink(to); // two names of one file: rename leaves both
        if (!names_sure(dir)) log_msg("secrets: after a power cut the old file may be found under its other name");
    }
    if (no) { unwritten(no); return ANEW_FAILED; }
    return ANEW_DONE;
}
Anew secret_begin_anew(void) {
    if (!secret_hold()) return ANEW_FAILED;
    Buf t = {.secret = true};
    Anew is = ANEW_NO_NEED; // it may open again by now
    const char *names[3] = {NULL};
    int n = 0;
    switch (file_load(&t, (u8[HEAD + SALT]){0})) {
    case FILE_NONE: case FILE_OPEN: break;
    case FILE_LATER: is = ANEW_FAILED; break; // it does not answer: nobody knows yet whether there is a need
    case FILE_NO_CHIP: case FILE_BROKEN: names[n++] = "store"; break;
    }
    buf_free(&t);
    List w[2];
    list_load(&w[0], WHERE), list_load(&w[1], LATEST);
    for (int i = 0; i < 2; i++) if (w[i].broken) names[n++] = w[i].name;
    const bool notes = n && !strcmp(names[0], "store") && !w[1].broken;
    if (is != ANEW_FAILED && notes && !given_up('f')) is = ANEW_FAILED;
    for (int i = 0; i < n && is != ANEW_FAILED; i++) is = begin_with(names[i]);
    if (is == ANEW_FAILED && notes && w[1].salt[0]) { // then the notes are right as they were
        char path[1100], dir[1100];
        store_path(path, LATEST), store_path(dir, "");
        if (!write_file(path, w[1].text.p, w[1].text.n, 0600) || !names_sure(dir)) log_msg("secrets: the notes do not say any more what was in the file");
    }
    for (int i = 0; i < 2; i++) buf_free(&w[i].text);
    if (is != ANEW_FAILED) why[0] = 0;
    secret_release();
    return is;
}
bool secret_can_migrate(void) {
    begin();
    Svc s;
    bool yes = file_exists() && svc_reach(&s) == SVC_OPEN;
    if (yes) svc_close(&s);
    end(true);
    return yes;
}
CLEAN(bool, secret_migrate, BELOW_256K, (void), ()) {
    if (!secret_hold()) return false;
    Svc s;
    Buf t = {.secret = true};
    u8 head[HEAD + SALT] = {0};
    const char *e[3];
    bool ok = false;
    switch (file_load(&t, head)) {
    case FILE_NONE: ok = true; break; // another process has done it
    case FILE_LATER: case FILE_NO_CHIP: case FILE_BROKEN: break;
    case FILE_OPEN:
        switch (svc_open(&s)) {
        case SVC_FAILED: break;
        case SVC_NONE: because("%s", say("There is no keyring to move them to.")); break;
        case SVC_OPEN:
            ok = true;
            for (size_t at = 0; ok && next_entry(&t, &at, e);) {
                if (str_ends(e[1], NUMBER)) continue;
                Entry entry = entry_get(&t, e[0], e[1]);
                const Last note = last_get(e[0], e[1]);
                const Look l = {.file = FILE_OPEN, .entry = entry, .note = note};
                if (note.says == NOTE_UNREAD) ok = false;
                else if (decide(&l) == PLACE_FILE) { // else a newer one is there already, or it was deleted
                    char *back = NULL;
                    why[0] = 0;
                    ok = svc_set(&s, e[0], e[1], e[2]) && svc_get(&s, e[0], e[1], &back, NULL) == RING_THERE && !strcmp(back, e[2]) && // seen there before it goes here
                         last_put(e[0], e[1], 'r', next_number(&t));
                    wipe_free(back);
                }
                entry_free(&entry);
            }
            svc_close(&s);
            // Only when the file has gone as well they have moved. That it may be there again after a power cut does no harm: the numbers in it are older than the notes
            if (ok) ok = file_save(&(Buf){0}, head) || (unwritten(errno), false);
            break;
        }
        break;
    }
    buf_free(&t);
    if (ok) why[0] = 0;
    secret_release();
    return ok;
}
