// A draft as JSON. What runs only while the program does (the ids of emails, the finished
// message, uploads) is not in it: who needs these keeps them beside it.
#include "mail/draft_json.h"
#include "crypto/crypto.h"
#include "pim/pim.h"
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

// By what a file is known in the versions of its draft. One that came out of a letter which says none gets it from the name that the server gives those bytes: so it is the same on each
// computer, and after a sudden end; any other one gets it by chance, and no letter that goes out says anything about what is in it
bool draft_mark_good(const char *s, size_t n) { return s && n == FILE_MARK && strspn(s, "0123456789abcdef") >= n; } // something may stand behind it
static char *mark_from(const char *what, int nth) {
    u8 h[32];
    if (what) { Buf b = {0}; buf_fmt(&b, "%d %s", nth, what); sha256(b.p, b.n, h); buf_free(&b); } else random_bytes(h, sizeof h);
    char *out = xmalloc(FILE_MARK + 1);
    for (int i = 0; i < FILE_MARK / 2; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
    return out;
}
void draft_marks(Draft *d) {
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        bool good = f->mark && draft_mark_good(f->mark, strlen(f->mark));
        for (int nth = 0;; nth++) {
            for (int k = 0; good && k < i; k++) good = !str_eq(d->files.v[k].mark, f->mark);
            if (good) break;
            free(f->mark);
            f->mark = mark_from(f->blob && *f->blob != '#' ? f->blob : NULL, nth), good = true;
        }
    }
}
static void put_some(JW *w, const char *key, const char *s) { if (s) jw_kstr(w, key, s); }
static void put_addrs(JW *w, const char *key, const Addrs *a) {
    jw_key(w, key);
    jw_arr(w);
    for (int i = 0; i < a->n; i++) { jw_obj(w); put_some(w, "name", a->v[i].name); jw_kstr(w, "email", a->v[i].email); jw_end_obj(w); }
    jw_end_arr(w);
}
static u64 hash_sum(const void *p, size_t n) { return hash_bytes(p, n, 589) >> 11 | 1; } // 53 bits, which a number of JSON holds; never 0
u64 draft_sum(const OutFile *f) { return hash_sum(f->data.p, f->data.n); }
u64 draft_stamp_of(const struct stat *st) { // which file it is, and in which state; never 0. Without the number of the disk, which can be another after the next start of the computer
    const i64 is[] = {(i64)st->st_ino, (i64)st->st_size, (i64)st->st_mtim.tv_sec, st->st_mtim.tv_nsec, (i64)st->st_ctim.tv_sec, st->st_ctim.tv_nsec};
    return hash_bytes(is, sizeof is, 1) >> 11 | 1; // 53 bits, as OutFile.sum
}
u64 draft_stamp(const char *path) { struct stat st; return path && !stat(path, &st) ? draft_stamp_of(&st) : 0; } // the file there as it is now; 0: none
// It is opened once, and what it is and what is in it come from there: at the path another one can lie a moment later, and the first one again after that. stamp: 0: it was written to meanwhile
bool draft_read(const char *path, Buf *out, u64 *stamp) {
    enum { MOST = 1 << 30 }; // servers take far less; they say so themselves
    struct stat st, after;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOCTTY);
    *stamp = 0;
    if (fd < 0) return false;
    const size_t had = out->n;
    bool ok = !fstat(fd, &st);
    if (ok && !S_ISREG(st.st_mode)) errno = S_ISDIR(st.st_mode) ? EISDIR : EINVAL, ok = false;
    if (ok && st.st_size > MOST) errno = EFBIG, ok = false;
    while (ok) {
        char part[65536];
        const ssize_t n = read(fd, part, sizeof part);
        if (n < 0 && errno == EINTR) continue;
        if (n > 0) buf_add(out, part, (size_t)n);
        if (out->n - had > MOST) errno = EFBIG, ok = false;
        if (n < 0) ok = false;
        if (n <= 0) break;
    }
    if (ok && !fstat(fd, &after) && draft_stamp_of(&after) == draft_stamp_of(&st)) *stamp = draft_stamp_of(&st);
    const int why = errno;
    close(fd);
    if (!ok) buf_free(out);
    errno = why;
    return ok;
}
bool draft_at_hand(const OutFile *f) { return f->path || (f->was && f->stamp && draft_stamp(f->was) == f->stamp); }
void draft_put(JW *w, const Draft *d, bool data) {
    jw_kint(w, "account", d->account);
    put_some(w, "identity", d->identity);
    put_some(w, "from", d->from);
    put_some(w, "mark", d->mark);
    if (*d->letter) jw_kstr(w, "letter", d->letter), jw_kint(w, "rev", d->rev);
    put_addrs(w, "to", &d->to); put_addrs(w, "cc", &d->cc); put_addrs(w, "bcc", &d->bcc); put_addrs(w, "replyTo", &d->reply_to);
    put_some(w, "subject", d->subject); put_some(w, "html", d->html); put_some(w, "text", d->text);
    jw_kbool(w, "plain", d->plain); jw_kbool(w, "receipt", d->ask_receipt); jw_kbool(w, "sign", d->sign); jw_kbool(w, "encrypt", d->encrypt);
    jw_kbool(w, "asAttachment", d->as_attachment);
    if (d->redirect) jw_kbool(w, "redirect", true);
    jw_kint(w, "priority", d->priority); jw_kint(w, "sendAt", d->send_at); jw_kint(w, "remindAt", d->remind_at);
    jw_key(w, "files");
    jw_arr(w);
    for (int i = 0; i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        jw_obj(w);
        put_some(w, "name", f->name); put_some(w, "type", f->type); put_some(w, "cid", f->cid); put_some(w, "path", f->path); put_some(w, "blob", f->blob); put_some(w, "kept", f->kept);
        if (f->blob_in) jw_kint(w, "blobIn", f->blob_in);
        put_some(w, "mark", f->mark);
        if (*f->store) jw_kstr(w, "blobOf", f->store);
        put_some(w, "sha", f->sha);
        put_some(w, "was", f->was);
        if (f->path && f->stamp) jw_kint(w, "stamp", (i64)f->stamp); // it is not read yet: the next start has to know which one was attached
        if (f->spot) jw_kint(w, "spot", MIN(f->spot, SPOT_BUSY));
        jw_kint(w, "size", (i64)f->size);
        const u64 sum = !f->data.n || (f->sum && f->was) ? f->sum : data ? 0 : draft_sum(f); // the second: it is in f->was again, and was counted when it was read
        if (sum) jw_kint(w, "sum", (i64)sum);
        if (data && !draft_at_hand(f) && f->data.n && f->data.n <= DRAFT_DATA) {
            Buf b = {0};
            base64_encode(f->data.p, f->data.n, false, &b);
            jw_kstr(w, "data", b.p);
            buf_free(&b);
        }
        jw_end_obj(w);
    }
    jw_end_arr(w);
}

static char *dup_of(const Json *o, const char *key) { const char *s = json_str(o, key); return s ? xstrdup(s) : NULL; }
static const Json *list_of(const Json *o, const char *key) { const Json *l = json_get(o, key); return l && l->type == J_ARR ? l->child : NULL; }
static void take_addrs(const Json *o, const char *key, Addrs *a) {
    for (const Json *j = list_of(o, key); j; j = j->next) {
        const char *name = json_str(j, "name"), *email = json_str(j, "email");
        if (email) vec_push(a, ((Addr){name && *name ? str_line(xstrdup(name)) : NULL, str_line(xstrdup(email))}));
    }
}
void draft_take(const Json *o, Draft *d) {
    d->account = (int)json_int(o, "account", 0);
    d->identity = dup_of(o, "identity");
    d->from = str_line(dup_of(o, "from"));
    d->mark = dup_of(o, "mark");
    snprintf(d->letter, sizeof d->letter, "%s", json_str(o, "letter") ? json_str(o, "letter") : "");
    d->rev = (int)CLAMP(json_int(o, "rev", 0), 0, 1 << 30);
    take_addrs(o, "to", &d->to); take_addrs(o, "cc", &d->cc); take_addrs(o, "bcc", &d->bcc); take_addrs(o, "replyTo", &d->reply_to);
    d->subject = str_line(dup_of(o, "subject")); d->html = dup_of(o, "html"); d->text = dup_of(o, "text");
    d->plain = json_bool(o, "plain", false); d->ask_receipt = json_bool(o, "receipt", false);
    d->sign = json_bool(o, "sign", false); d->encrypt = json_bool(o, "encrypt", false); d->as_attachment = json_bool(o, "asAttachment", false);
    d->redirect = json_bool(o, "redirect", false);
    d->priority = CLAMP((int)json_int(o, "priority", 0), -1, 1);
    d->send_at = json_int(o, "sendAt", 0); d->remind_at = json_int(o, "remindAt", 0);
    for (const Json *j = list_of(o, "files"); j; j = j->next) {
        OutFile f = {.name = str_line(dup_of(j, "name")), .type = str_line(dup_of(j, "type")), .cid = dup_of(j, "cid"), .path = dup_of(j, "path"), .blob = dup_of(j, "blob"),
                     .mark = dup_of(j, "mark"), .size = (u64)MAX(json_int(j, "size", 0), 0), .blob_in = (int)json_int(j, "blobIn", 0), .kept = dup_of(j, "kept"), .sum = (u64)MAX(json_int(j, "sum", 0), 0),
                     .was = dup_of(j, "was"), .stamp = (u64)MAX(json_int(j, "stamp", 0), 0), .sha = dup_of(j, "sha"), .spot = (int)CLAMP(json_int(j, "spot", 0), 0, SPOT_BUSY)};
        snprintf(f.store, sizeof f.store, "%s", json_str(j, "blobOf") ? json_str(j, "blobOf") : "");
        if (!(f.sum & 1)) f.sum = 0;
        const char *data = json_str(j, "data");
        if (data) base64_decode(data, strlen(data), &f.data);
        if (f.blob) f.progress = 1;
        if (!f.name) f.name = xstrdup("file");
        vec_push(&d->files, f);
    }
    draft_marks(d); // of an earlier version of the program
}
// The one door through which the bytes of a file leave: they have to be those that were attached, as the composer has left them (compose_photos.c). In memory they are in
// OutFile.data, and OutFile.sum is their hash. Where they are not in memory any more they are read from where they came (draft_from), have what was taken out of them then taken out
// again, and have to have that hash. Until the composer has read a file there is no hash; then it has to be the very file that was attached (OutFile.stamp), and it goes without what may
// say where it was taken. Neither of the two: an earlier version of the program wrote nothing down, nobody knows whether it is what was attached, and nothing is taken
extern __typeof(photo_bare) photo_bare __attribute__((weak)); // single tests go without
const char *draft_from(const OutFile *f) { return f->path ? f->path : f->was; }
bool draft_bytes(const OutFile *f, Buf *out) { u64 stamp; size_t size; return draft_bytes_of(f, out, &stamp, &size); }
bool draft_bytes_of(const OutFile *f, Buf *out, u64 *stamp, size_t *size) { // stamp, size: of the file that they were read from, or 0. False: errno is ESTALE when it is another file by now
    *stamp = 0, *size = 0;
    if (f->data.n) { buf_add(out, f->data.p, f->data.n); return true; }
    Buf raw = {0}, bare = {0};
    if (!draft_from(f)) { errno = ENOENT; return false; }
    if (!draft_read(draft_from(f), &raw, stamp)) return false;
    *size = raw.n;
    if (f->sum && f->sum == hash_sum(raw.p, raw.n)) { *out = raw; return true; }
    bool same = f->sum || (f->path && f->stamp && f->stamp == *stamp);
    if (same) {
        const PhotoIs is = photo_bare ? photo_bare(raw.p, raw.n, &bare) : PHOTO_NONE;
        same = f->sum ? bare.n && hash_sum(bare.p, bare.n) == f->sum : is == PHOTO_NONE || bare.n;
    }
    if (same && bare.n) *out = bare, bare = (Buf){0}; else if (same) *out = raw, raw = (Buf){0};
    buf_free(&raw), buf_free(&bare);
    if (!same) errno = ESTALE;
    return same;
}
bool draft_is(const OutFile *f, const void *p, size_t n) { // what comes back from a sealed copy, whose name may be of an earlier version of the program: a number, which another file can have as well
    char sha[44];
    if (!f->sum) return true; // nobody knows
    return f->sha ? kept_sha(p, n, sha), str_eq(sha, f->sha) : hash_sum(p, n) == f->sum;
}
void draft_photo_again(OutFile *f) {
    if (f->sum) return; // it is known what it was: compose_photos.c reads it again, and takes nothing else
    if (!f->was || f->data.n || access(f->was, R_OK)) return;
    free(f->path), f->path = f->was, f->was = NULL;
    free(f->blob), f->blob = NULL, f->blob_in = 0, f->progress = 0;
    f->sum = 0, f->spot = f->spot == SPOT_TAKEN || f->spot == SPOT_OUT ? SPOT_WANTED : f->spot == SPOT_STAYS ? SPOT_AS_IT_IS : SPOT_LOOK;
}
void draft_to_json(const Draft *d, Buf *out) {
    JW w = {0};
    jw_obj(&w);
    draft_put(&w, d, true);
    jw_end_obj(&w);
    buf_add(out, w.b.p, w.b.n);
    buf_free(&w.b);
}
bool draft_from_json(const char *s, size_t n, Draft *d) {
    Arena a = {0};
    const Json *o = json_parse(&a, s, n);
    *d = (Draft){0};
    bool ok = o && o->type == J_OBJ;
    if (ok) draft_take(o, d);
    for (int i = 0; i < d->files.n; i++) { // too large to be in it: it lies beside it, sealed. One of which nothing but the name is left stays as well, and the composer says so (634)
        OutFile *f = &d->files.v[i];
        draft_photo_again(f);
        if (!f->path && !f->blob && !f->data.n && f->kept && (!f->was || access(f->was, R_OK))) f->blob = f->kept, f->kept = NULL, f->blob_in = d->account, f->progress = 1;
    }
    arena_free(&a);
    return ok;
}

// ── Who writes ──────────────────────────────────────────────────
Identity *draft_sender(const Draft *d) { // NULL: the one that was chosen is not there, or none was chosen
    Account *a = account_get(d->account);
    const char *from = d->from && *d->from ? d->from : NULL, *id = d->identity && *d->identity ? d->identity : NULL;
    for (int i = 0; a && id && i < a->identities.n; i++) if (str_eq(a->identities.v[i].id, id) && (!from || str_ieq(a->identities.v[i].email, from))) return &a->identities.v[i];
    for (int i = 0; a && from && i < a->identities.n; i++) if (str_ieq(a->identities.v[i].email, from)) return &a->identities.v[i]; // "#17" has got its id meanwhile, or the server has made it anew
    return NULL;
}

void draft_wishes(const Draft *d, Buf *out) {
    if (d->sign) buf_str(out, "sign");
    if (d->remind_at) buf_fmt(out, "%sremind=%lld", out->n ? "; " : "", (long long)d->remind_at);
}

// ── Marks of drafts ─────────────────────────────────────────────
enum { MARK = 24, HERE = 8, LINE = 8 };
static char here[HERE + 1];
static void here_make(void) { // needs nothing kept: the keyring may be locked. A copy of our files on another computer is another one
    Buf b = {0};
    u8 h[32];
    char data[1024];
    dir_own(data, DIR_DATA); // the demo may be the first who asks, and it is asked once only
    if (read_file("/etc/machine-id", &b) && b.n >= 32) {
        buf_fmt(&b, " fosta drafts %u %s", (unsigned)getuid(), data);
        sha256(b.p, b.n, h);
    } else random_bytes(h, sizeof h); // not known: then the versions of earlier runs count as written elsewhere, and stay
    for (int i = 0; i < HERE / 2; i++) snprintf(here + 2 * i, 3, "%02x", h[i]);
    buf_free(&b);
}
const char *mark_here(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, here_make);
    return here;
}
static bool mark_whole(const char *mark) {
    size_t n = mark ? strlen(mark) : 0;
    return n == MARK || (n == MARK + 1 + LINE && mark[MARK] == '-');
}
static const char *version_of(const char *id, const char *mark, u64 *when) { // what stands behind the time: the computer, and the line. NULL: another letter
    if (!id || !mark_whole(mark)) return NULL;
    id += *id == '<';
    if (strncmp(id, mark, MARK) || id[MARK] != '.') return NULL;
    char *end;
    *when = strtoull(id + MARK + 1, &end, 16);
    return *end == '.' && end > id + MARK + 1 ? end + 1 : NULL;
}
static bool ends(char c) { return !c || c == '@'; }
static const char *line_in(const char *at) { // behind the computer; NULL: the first line, which has no name
    return at[HERE] == '.' && strspn(at + HERE + 1, "0123456789abcdef") == LINE && ends(at[HERE + 1 + LINE]) ? at + HERE + 1 : NULL;
}
void mark_version(Buf *out, const char *mark, u64 when) {
    buf_fmt(out, "%.*s.%llx.%s", MARK, mark, (unsigned long long)when, mark_here());
    if (strlen(mark) > MARK) buf_fmt(out, ".%s", mark + MARK + 1);
}
bool mark_of(const char *id, const char *mark, u64 *when) {
    const char *at = version_of(id, mark, when);
    if (!at || strncmp(at, mark_here(), HERE)) return false;
    const char *line = line_in(at);
    return mark[MARK] ? line && !strncmp(line, mark + MARK + 1, LINE) : ends(at[HERE]);
}
bool mark_other(const char *id, const char *mark, bool *here_too) {
    u64 when;
    const char *at = version_of(id, mark, &when);
    if (!at || mark_of(id, mark, &when)) return false;
    *here_too = !strncmp(at, mark_here(), HERE);
    return true;
}
void letter_beside(char letter[17], int rev) {
    u8 h[32];
    Buf b = {0};
    buf_fmt(&b, "letter beside %d %.16s", rev, letter);
    sha256(b.p, b.n, h);
    buf_free(&b);
    for (int i = 0; i < 8; i++) snprintf(letter + 2 * i, 3, "%02x", h[i]);
}
char *mark_beside(const char *mark, int rev) {
    u8 h[32];
    Buf b = {0}, out = {0};
    buf_fmt(&b, "beside %d %s", rev, mark);
    sha256(b.p, b.n, h);
    for (int i = 0; i < MARK / 2; i++) buf_fmt(&out, "%02x", h[i]);
    if (*mark == 'r') out.p[0] = 'r'; // see draft_name
    buf_free(&b);
    return out.p;
}
char *mark_in(const char *id) {
    u64 when;
    if (!id) return NULL;
    id += *id == '<';
    size_t own = *id == 'r'; // of a redirected letter, see draft_name
    if (own + strspn(id + own, "0123456789abcdef") != MARK) return NULL;
    char *mark = xstrndup(id, MARK);
    const char *at = version_of(id, mark, &when), *line = at ? line_in(at) : NULL;
    if (!at) { free(mark); return NULL; }
    if (!strncmp(at, mark_here(), HERE) && !line) return mark;
    Buf b = {0};
    buf_fmt(&b, "%s-", mark);
    free(mark);
    if (!strncmp(at, mark_here(), HERE)) buf_fmt(&b, "%.*s", LINE, line);
    else { // from here on it is written on two computers
        u8 r[LINE / 2];
        random_bytes(r, sizeof r);
        for (int i = 0; i < LINE / 2; i++) buf_fmt(&b, "%02x", r[i]);
    }
    return b.p;
}
