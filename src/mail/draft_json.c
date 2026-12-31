// A draft as JSON. What runs only while the program does (the ids of emails, the finished
// message, uploads) is not in it: who needs these keeps them beside it.
#include "mail/draft_json.h"
#include "crypto/crypto.h"
#include "pim/pim.h"
#include <pthread.h>
#include <unistd.h>

static void put_some(JW *w, const char *key, const char *s) { if (s) jw_kstr(w, key, s); }
static void put_addrs(JW *w, const char *key, const Addrs *a) {
    jw_key(w, key);
    jw_arr(w);
    for (int i = 0; i < a->n; i++) { jw_obj(w); put_some(w, "name", a->v[i].name); jw_kstr(w, "email", a->v[i].email); jw_end_obj(w); }
    jw_end_arr(w);
}
int draft_twins(const Draft *d, int i) { int n = 0; for (int k = 0; k < i; k++) n += d->files.v[k].size == d->files.v[i].size && str_eq(d->files.v[k].name, d->files.v[i].name); return n; }
u64 draft_sum(const OutFile *f) { return hash_bytes(f->data.p, f->data.n, 589) >> 11 | 1; } // 53 bits, which a number of JSON holds; never 0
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
        put_some(w, "was", f->was);
        if (f->spot) jw_kint(w, "spot", MIN(f->spot, SPOT_BUSY));
        jw_kint(w, "size", (i64)f->size);
        const u64 sum = f->data.n ? data ? 0 : draft_sum(f) : f->sum;
        if (sum) jw_kint(w, "sum", (i64)sum);
        if (data && !f->path && !f->was && f->data.n && f->data.n <= DRAFT_DATA) {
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
                     .size = (u64)MAX(json_int(j, "size", 0), 0), .blob_in = (int)json_int(j, "blobIn", 0), .kept = dup_of(j, "kept"), .sum = (u64)MAX(json_int(j, "sum", 0), 0),
                     .was = dup_of(j, "was"), .spot = (int)CLAMP(json_int(j, "spot", 0), 0, SPOT_BUSY)};
        const char *data = json_str(j, "data");
        if (data) base64_decode(data, strlen(data), &f.data);
        if (f.blob) f.progress = 1;
        if (!f.name) f.name = xstrdup("file");
        vec_push(&d->files, f);
    }
}
extern __typeof(photo_place_out) photo_place_out __attribute__((weak)); // single tests go without
static bool open_yet(const OutFile *f) { return f->spot == SPOT_LOOK || f->spot == SPOT_WANTED || f->spot >= SPOT_BUSY; }
bool draft_photo_get(const OutFile *f, Buf *out) {
    const bool looks = f->path && open_yet(f); // the draft is saved while the composer still looks at it: then it is done here as well
    const char *from = looks ? f->path : !f->path ? f->was : NULL;
    if (!from || !photo_place_out || !read_file(from, out)) return false;
    const PhotoPlace is = photo_place_out(out, false);
    return is == PHOTO_PLACE_GONE || (looks && is == PHOTO_NOWHERE);
}
const char *draft_path(const OutFile *f) { return open_yet(f) ? NULL : f->path; }
void draft_photo_again(OutFile *f) {
    if (!f->was || f->data.n || access(f->was, R_OK)) return;
    free(f->path), f->path = f->was, f->was = NULL;
    free(f->blob), f->blob = NULL, f->blob_in = 0, f->progress = 0;
    f->spot = SPOT_WANTED;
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
        if (!f->path && !f->blob && !f->data.n && f->kept) f->blob = f->kept, f->kept = NULL, f->blob_in = d->account, f->progress = 1;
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
