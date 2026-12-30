// A draft as JSON. What runs only while the program does (the ids of emails, the finished
// message, uploads) is not in it: who needs these keeps them beside it.
#include "mail/draft_json.h"
#include "crypto/crypto.h"
#include <pthread.h>
#include <unistd.h>

static void put_some(JW *w, const char *key, const char *s) { if (s) jw_kstr(w, key, s); }
static void put_addrs(JW *w, const char *key, const Addrs *a) {
    jw_key(w, key);
    jw_arr(w);
    for (int i = 0; i < a->n; i++) { jw_obj(w); put_some(w, "name", a->v[i].name); jw_kstr(w, "email", a->v[i].email); jw_end_obj(w); }
    jw_end_arr(w);
}
void draft_put(JW *w, const Draft *d, bool data) {
    jw_kint(w, "account", d->account);
    put_some(w, "identity", d->identity);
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
        jw_kint(w, "size", (i64)f->size);
        if (data && !f->path && f->data.n && f->data.n <= DRAFT_DATA) {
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
                     .size = (u64)MAX(json_int(j, "size", 0), 0), .blob_in = (int)json_int(j, "blobIn", 0), .kept = dup_of(j, "kept")};
        const char *data = json_str(j, "data");
        if (data) base64_decode(data, strlen(data), &f.data);
        if (f.blob) f.progress = 1;
        if (!f.name) f.name = xstrdup("file");
        vec_push(&d->files, f);
    }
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
    for (int i = d->files.n - 1; i >= 0; i--) { // too large to be kept: only a name is left of it
        OutFile *f = &d->files.v[i];
        if (f->path || f->blob || f->data.n) continue;
        free(f->name), free(f->type), free(f->cid), free(f->kept);
        vec_del(&d->files, i);
    }
    arena_free(&a);
    return ok;
}

// ── Marks of drafts ─────────────────────────────────────────────
enum { MARK = 24, HERE = 8, LINE = 8 };
static char here[HERE + 1];
static void here_make(void) { // needs nothing kept: the keyring may be locked. A copy of our files on another computer is another one
    Buf b = {0};
    u8 h[32];
    if (read_file("/etc/machine-id", &b) && b.n >= 32) {
        buf_fmt(&b, " fosta drafts %u %s", (unsigned)getuid(), dir_data());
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
