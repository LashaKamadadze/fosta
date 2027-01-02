// Writing: drafts that show in their mailbox as they grow, the outbox, answers
// and forwards, templates, and mail from and to files.
#include <limits.h>
#include <fcntl.h>
#include <sys/mman.h>
#include "crypto/crypto.h"
#include "mail/model.h"
#include "mail/draft_json.h"
#include "mail/jmap_map.h"
#include "html/html.h"
#include "pim/mime_code.h"
#include "pim/pim.h"
#include "pim/mime_code.h"
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>

// ── Drafts as values ────────────────────────────────────────────
static void outfile_free(OutFile *f) { free(f->name); free(f->type); free(f->cid); free(f->path); free(f->blob); free(f->error); free(f->kept); free(f->was); free(f->mark); free(f->sha); buf_free(&f->data); }
int fsync(int fd), close(int fd); // of unistd.h, whose dup is not ours
static char *dup(const char *s) { return s ? xstrdup(s) : NULL; }
void draft_copy(Draft *to, const Draft *d) {
    Draft c = *d;
    c.identity = dup(d->identity); c.subject = dup(d->subject); c.html = dup(d->html); c.text = dup(d->text); c.sealed = dup(d->sealed); c.mark = dup(d->mark);
    c.from = dup(d->from);
    c.to = c.cc = c.bcc = c.reply_to = (Addrs){0};
    addrs_copy(&c.to, &d->to); addrs_copy(&c.cc, &d->cc); addrs_copy(&c.bcc, &d->bcc); addrs_copy(&c.reply_to, &d->reply_to);
    memset(&c.files, 0, sizeof c.files);
    for (int i = 0; i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        float done = f->blob || f->progress >= 1 ? f->progress : 0; // an upload under way belongs to the draft it began in: a copy has to begin its own
        OutFile n = {dup(f->name), dup(f->type), dup(f->cid), dup(f->path), {0}, dup(f->blob), f->size, done, dup(f->error), f->blob_in, dup(f->kept), f->sum, 0, dup(f->was), f->spot, f->stamp, dup(f->mark), {0}, dup(f->sha)};
        memcpy(n.store, f->store, sizeof n.store);
        if (f->data.n) buf_add(&n.data, f->data.p, f->data.n);
        vec_push(&c.files, n);
    }
    *to = c;
}

static void draft_lines(Draft *d) { // on its way out: a line end in one of these would be a header, or words, of somebody else's
    str_line(d->subject);
    Addrs *all[] = {&d->to, &d->cc, &d->bcc, &d->reply_to};
    for (int k = 0; k < COUNT(all); k++) for (int i = 0; i < all[k]->n; i++) str_line(all[k]->v[i].name), str_line(all[k]->v[i].email);
    for (int i = 0; i < d->files.n; i++) str_line(d->files.v[i].name), str_line(d->files.v[i].type), str_line(d->files.v[i].cid);
}

// Uploads that still run, and whose they are
typedef struct { Draft *d; int id, account, taken, no; bool only; } Upload; // taken: a number of draft_take_back. only: it is read for its hash, and nothing goes up
static Vec(Upload *) uploads;
static void uploads_leave(const Draft *d) { for (int i = 0; i < uploads.n; i++) if (uploads.v[i]->d == d) uploads.v[i]->d = NULL; }
void draft_file_out(Draft *d, int i) { outfile_free(&d->files.v[i]); vec_del(&d->files, i); }
void draft_free(Draft *d) {
    if (!d) return;
    uploads_leave(d);
    addrs_free(&d->to); addrs_free(&d->cc); addrs_free(&d->bcc); addrs_free(&d->reply_to);
    free(d->identity); free(d->subject); free(d->html); free(d->text); free(d->sealed); free(d->mark);
    free(d->from);
    for (int i = 0; i < d->files.n; i++) outfile_free(&d->files.v[i]);
    vec_free(&d->files);
    *d = (Draft){0};
}
extern __typeof(engine_store) engine_store __attribute__((weak)); // single tests go without
static void blob_of_now(OutFile *f) { snprintf(f->store, sizeof f->store, "%s", engine_store && f->blob && *f->blob != '#' ? engine_store(f->blob_in) : ""); } // its name has just come from there
static OutFile *upload_file(const Upload *u) { // the composer may have moved or removed it
    if (!u->d || u->d->id != u->id || u->d->account != u->account) return NULL; // a blob of one account means nothing in another
    for (int i = 0; i < u->d->files.n; i++) {
        OutFile *f = &u->d->files.v[i];
        if (!f->blob && f->no == u->no) return f; // not by name and size: the one before it may have been taken out, and was another one (655)
    }
    return NULL;
}
static void named_forget(int account, const char *was);
static void uploaded(const char *blob, const char *err, float progress, void *user) {
    Upload *u = user;
    if (blob) named_forget(u->account, blob);
    OutFile *f = upload_file(u);
    if (f) {
        f->progress = progress;
        if (blob) { set_str(&f->blob, blob); f->blob_in = u->account; f->progress = 1; blob_of_now(f); }
        if (err) set_str(&f->error, err);
    }
    if (blob || err) {
        for (int i = 0; i < uploads.n; i++) if (uploads.v[i] == u) { vec_del(&uploads, i); break; }
        free(u);
    }
    touch(CH_OUTBOX);
}
// Files are read by a thread of their own; they can be large and lie on slow disks
typedef struct { OutFile f; char *type; int account; Upload *up; Buf data; char sha[44], err[256]; } Reading; // f: where it lies, and which one it is
static void upload_start(int account, const Buf *data, const char *type, Upload *u) {
    if (m.demo) demo_upload(data->p, data->n, uploaded, u);
    else engine_upload(account, data->p, data->n, type, uploaded, u);
}
static void read_done(void *user) {
    Reading *r = user;
    Upload *u = r->up;
    OutFile *f = NULL;
    for (int i = 0; u->d && i < u->d->files.n && !f; i++) if (u->d->files.v[i].no == u->no) f = &u->d->files.v[i];
    if (f && !*r->err) f->sum = r->f.sum, f->size = r->data.n, set_str(&f->sha, r->sha);
    u->only |= u->d && u->d->encrypt; // switched on while it was read: nothing of it goes to the server in the clear
    if (u->only) {
        if (f && *r->err) set_str(&f->error, r->err);
        if (f) f->progress = *r->err ? 0 : 1;
        for (int i = 0; i < uploads.n; i++) if (uploads.v[i] == u) { vec_del(&uploads, i); break; }
        free(u);
        touch(CH_OUTBOX);
    }
    else if (*r->err || !m.ready || !upload_file(u)) uploaded(NULL, r->err, 0, r->up); // or it was taken out of the letter meanwhile: then nobody is given it
    else upload_start(r->account, &r->data, r->type, r->up);
    buf_free(&r->data);
    free(r->f.path); free(r->type); free(r);
}
static void *read_run(void *user) {
    Reading *r = user;
    u64 stamp;
    size_t size;
    const char *path = r->f.path, *name = strrchr(path, '/');
    if (draft_bytes_of(&r->f, &r->data, &stamp, &size)) r->f.sum = draft_sum(&(OutFile){.data = r->data}), kept_sha(r->data.p, r->data.n, r->sha);
    else if (errno == EFBIG) snprintf(r->err, sizeof r->err, "%s", tr("This file is too large to send by mail."));
    else if (errno == ESTALE) snprintf(r->err, sizeof r->err, tr("“%.120s” has changed since it was attached. Attach it once more."), name ? name + 1 : path);
    else file_unread(path, r->err);
    loop_post(read_done, r);
    return NULL;
}
void draft_attach(Draft *d, int file) {
    if (file < 0 || file >= d->files.n) return;
    if (!d->id) d->id = temp_next();
    draft_marks(d); // before the server hears of it
    OutFile *f = &d->files.v[file];
    set_str(&f->error, NULL);
    f->progress = 0;
    if (!f->type) f->type = xstrdup("application/octet-stream");
    struct stat st;
    if (f->data.n) f->size = f->data.n;
    else if (f->path && !stat(f->path, &st)) f->size = (u64)st.st_size;
    if (d->encrypt) { // it goes inside the finished letter, and never by itself
        f->progress = 1;
        char why[256];
        if (f->path && !f->data.n && stat(f->path, &st)) file_unread(f->path, why), set_str(&f->error, why);
        if (!f->path || f->data.n || (f->sum && f->sha) || f->error || m.demo) return;
        f->progress = .5f; // it is read for its hash
    }
    Upload *u = xcalloc(1, sizeof *u);
    static int last;
    *u = (Upload){d, d->id, d->account, .no = f->no = ++last};
    vec_push(&uploads, u);
    if (f->data.n || (!f->path && !f->was) || !f->size) { upload_start(d->account, &f->data, f->type, u); return; }
    Reading *r = xcalloc(1, sizeof *r);
    r->f = (OutFile){.path = dup(draft_from(f)), .sum = f->sum, .stamp = f->stamp}; r->type = xstrdup(f->type); r->account = d->account; r->up = u, u->only = d->encrypt;
    pthread_t t;
    if (!pthread_create(&t, NULL, read_run, r)) pthread_detach(t);
    else { snprintf(r->err, sizeof r->err, "%s", tr("This file is too large to read just now. Close some programs and try again.")); loop_post(read_done, r); }
}

// ── HTML or text ────────────────────────────────────────────────
extern __typeof(html_sanitize) html_sanitize __attribute__((weak)); // some tests do without them
static char *preview_of(const char *text);
bool email_settle(Email *e) {
    if (!e->html) return false;
    bool found = email_hollow(e) && words_in(e->text); // the preview may have come from the hidden words
    if (found || html_hollow(e->html, e->text)) set_str(&e->html, NULL);
    else if (e->text && !words_in(e->text)) set_str(&e->text, NULL);
    else return false;
    if (!found && words_in(e->preview)) return false;
    Buf t = {0};
    if (e->text) buf_str(&t, e->text); else html_words(e->html, strlen(e->html), &t);
    char *now = preview_of(t.p);
    buf_free(&t);
    bool same = str_eq(now, e->preview);
    after_frame(free, e->preview);
    e->preview = now;
    return !same;
}

// ── A draft as an email ─────────────────────────────────────────
static Identity *identity_of(int account, const char *id) {
    Identity *who = draft_sender(&(Draft){.account = account, .identity = (char *)id});
    Account *a = account_of(account);
    return who ? who : a && a->identities.n ? &a->identities.v[0] : NULL;
}
static char *preview_of(const char *text) {
    Buf b = {0};
    buf_str(&b, "");
    bool space = true;
    for (const char *s = text; s && *s && b.n < 250; s++) {
        bool sp = (u8)*s <= ' ';
        if (!sp || !space) buf_ch(&b, sp ? ' ' : *s);
        space = sp;
    }
    while (b.n && (b.p[b.n - 1] & 0xC0) == 0x80 && b.n > 246) b.p[--b.n] = 0; // whole characters
    if (b.n > 246 && (u8)b.p[b.n - 1] >= 0xC0) b.p[--b.n] = 0;
    while (b.n && b.p[b.n - 1] == ' ') b.p[--b.n] = 0;
    return b.p ? few_spaces(b.p) : xstrdup("");
}
void draft_to_email(const Draft *d, Email *e) {
    Identity *who = draft_sender(d);
    Account *a = account_of(d->account);
    if (!who && !d->from) who = identity_of(d->account, d->identity);
    // What it was a moment ago may be on the screen: it goes away together
    Email *was = xcalloc(1, sizeof *was);
    was->from = e->from; was->to = e->to; was->cc = e->cc; was->bcc = e->bcc; was->reply_to = e->reply_to; was->preview = e->preview;
    memcpy(&was->files, &e->files, sizeof was->files);
    e->from = e->to = e->cc = e->bcc = e->reply_to = (Addrs){0};
    memset(&e->files, 0, sizeof e->files);
    after_frame(email_old, was);
    if (who) addr_push(&e->from, who->name, who->email);
    else if (d->from) addr_push(&e->from, NULL, d->from);
    else if (a) addr_push(&e->from, a->name, a->email);
    addrs_copy(&e->to, &d->to); addrs_copy(&e->cc, &d->cc); addrs_copy(&e->bcc, &d->bcc); addrs_copy(&e->reply_to, &d->reply_to);
    set_str(&e->subject, d->subject ? d->subject : "");
    set_str(&e->html, d->plain ? NULL : d->html);
    set_str(&e->text, d->plain ? d->text : NULL);
    Buf t = {0};
    if (d->plain || !d->html) buf_str(&t, d->text ? d->text : "");
    else html_words(d->html, strlen(d->html), &t);
    e->preview = preview_of(t.p);
    e->size = t.n + (d->html ? strlen(d->html) : 0) + 400;
    buf_free(&t);
    e->body = BODY_READY;
    e->date = e->sent = clock_now();
    set_str(&e->written, d->mark ? d->mark : "");
    e->flags = (e->flags & ~(u32)F_ATTACH) | F_SEEN;
    for (int i = 0; i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        char part[16];
        snprintf(part, sizeof part, "%d", i + 2);
        Attachment x = {xstrdup(part), dup(f->blob), dup(f->name), dup(f->type), dup(f->cid), f->size, f->cid != NULL, dup(f->mark)};
        vec_push(&e->files, x);
        if (!f->cid) e->flags |= F_ATTACH;
        e->size += f->size * 4 / 3;
    }
    const Email *r = email_get(d->reply_to_email);
    if (!r) return;
    set_str(&e->in_reply_to, r->message_id);
    Buf refs = {0};
    buf_fmt(&refs, "%s%s%s", r->references ? r->references : "", r->references ? " " : "", r->message_id ? r->message_id : "");
    after_frame(free, e->references);
    e->references = refs.p;
}

// ── Saving as one writes ────────────────────────────────────────
static int take_back(int account, int draft_email, int id, const char *mark, bool sealed, Draft *goes_on);
static int draft_goes(Draft *d, bool goes_on);
typedef struct { int id, email; Draft last; bool dirty; int waiting, timer; } Open; // email: its place in the drafts mailbox
static Vec(Open *) opened;
static Open *open_find(int id) { for (int i = 0; i < opened.n; i++) if (opened.v[i]->id == id) return opened.v[i]; return NULL; }
static void open_drop(Open *o) {
    for (int i = 0; i < opened.n; i++) if (opened.v[i] == o) { vec_del(&opened, i); break; }
    if (o->timer) loop_cancel(o->timer);
    draft_free(&o->last);
    free(o);
}
static void saved_key(const char *letter, char out[40]) { snprintf(out, 40, "op-saved/%.16s", letter); }
static u64 draft_says(const Draft *d) { // all that somebody would miss of it. After Undo the letter is saved once more with nothing changed: that one is later, and not newer (out_older)
    Buf b = {0};
    const Addrs *to[] = {&d->to, &d->cc, &d->bcc};
    for (int l = 0; l < COUNT(to); l++) for (int i = 0; i < to[l]->n; i++) buf_fmt(&b, "%d %s\n", l, to[l]->v[i].email ? to[l]->v[i].email : "");
    buf_fmt(&b, "%s\n%d %d %d\n", d->subject ? d->subject : "", d->plain, d->sign, d->ask_receipt);
    const char *words = d->plain || !d->html ? d->text : d->html;
    const bool html = words && words != d->text;
    for (const char *c = words ? words : ""; *c;) { // the blanks are written anew when a letter opens, as &nbsp; or as a space. In plain text the end of a line is one of its words, and so many blanks are so many
        const int blank = html && str_starts(c, "&nbsp;") ? 6 : str_starts(c, "\xC2\xA0") ? 2 : html ? (u8)*c <= ' ' : *c == ' ';
        if (!blank) buf_ch(&b, *c); else if (!html || b.p[b.n - 1] != ' ') buf_ch(&b, ' ');
        c += blank ? blank : 1;
    }
    for (int i = 0; i < d->files.n; i++) buf_fmt(&b, "\n%s %llu", d->files.v[i].name ? d->files.v[i].name : "", (unsigned long long)d->files.v[i].size);
    const u64 is = hash_bytes(b.p, b.n, 7);
    buf_free(&b);
    return is;
}
static bool saved_same(const Draft *d) { // does what was saved last say the same?
    char key[40];
    unsigned long long says = 0;
    saved_key(d->letter, key);
    char *is = engine_load_blob(key);
    const bool same = is && sscanf(is, "%*d %*d %*60s %llx", &says) == 1 && says == draft_says(d);
    free(is);
    return same;
}
bool draft_saved_unsent(const char *letter) {
    char key[40], word[8] = "";
    saved_key(letter, key);
    char *is = !m.demo && *letter ? engine_load_blob(key) : NULL;
    const bool unsent = is && sscanf(is, "%*d %*d %*60s %*x %7s", word) == 1 && str_eq(word, "unsent");
    free(is);
    return unsent;
}
int draft_saved_rev(const char *letter) {
    char key[40];
    saved_key(letter, key);
    char *is = !m.demo && *letter ? engine_load_blob(key) : NULL;
    int rev = 0;
    if (is && sscanf(is, "%*d %d", &rev) != 1) rev = 0;
    free(is);
    return rev;
}
char *draft_saved_mark(const char *letter) {
    char key[40], mark[64] = "";
    saved_key(letter, key);
    char *is = !m.demo && *letter ? engine_load_blob(key) : NULL;
    if (is && sscanf(is, "%*d %*d %60s", mark) != 1) *mark = 0;
    free(is);
    return *mark ? xstrdup(mark) : NULL;
}
extern __typeof(engine_draft_waits) engine_draft_waits __attribute__((weak)); // single tests go without
bool draft_waits_here(int account, const char *mark, Draft *out) { return !m.demo && mark && engine_draft_waits && engine_draft_waits(account, mark, out); }
extern __typeof(engine_draft_waits_over) engine_draft_waits_over __attribute__((weak));
void draft_waits_over(void) { if (!m.demo && engine_draft_waits_over) engine_draft_waits_over(); }
static void saved_gone(const Draft *d) { // it lies there no more
    char key[40];
    if (m.demo || !d || !draft_saved_rev(d->letter)) return;
    saved_key(d->letter, key);
    engine_save_blob(key, NULL);
}
static void open_send(void *user) {
    Open *o = user;
    if (o->timer) loop_cancel(o->timer);
    o->timer = 0;
    if (!o->dirty) return;
    o->dirty = false;
    Op *op = op_new(OP_DRAFT, o->last.account);
    op->temp = o->id;
    op->draft = xcalloc(1, sizeof *op->draft);
    draft_copy(op->draft, &o->last);
    draft_lines(op->draft);
    o->waiting++;
    if (m.demo || !*op->draft->letter) { send_op(op); return; }
    // Which version it is, in one record with the order: the composer's copy may be an older one, when the disk was full or slow, and then it may not take the place of this one after the next start
    char key[40], rev[150];
    saved_key(op->draft->letter, key), snprintf(rev, sizeof rev, "%lld %d %.60s %llx%s", (long long)clock_now(), op->draft->rev, op->draft->mark ? op->draft->mark : "", (unsigned long long)draft_says(&o->last), o->last.unsent ? " unsent" : ""); // the time: notes_over
    engine_push_with(op, key, rev);
}
static Vec(char *) unused; // marks of this run under which nothing was saved yet: there is nothing to look for
static bool mark_unused(const char *mark, bool now_used) {
    for (int i = 0; mark && i < unused.n; i++) {
        if (!str_eq(unused.v[i], mark)) continue;
        if (now_used) { free(unused.v[i]); vec_del(&unused, i); }
        return true;
    }
    return false;
}
void draft_name(Draft *d) {
    u8 r[12];
    Buf b = {0};
    random_bytes(r, sizeof r);
    for (int i = 0; !d->letter[14] && i < 8; i++) snprintf(d->letter + 2 * i, 3, "%02x", r[i]);
    if (d->mark && *d->mark) return;
    random_bytes(r, sizeof r);
    for (int i = 0; i < 12; i++) buf_fmt(&b, "%02x", r[i]);
    if (d->redirect) b.p[0] = 'r'; // the server gives a draft back without any other sign that none of it is the writer's own
    free(d->mark);
    d->mark = b.p;
    vec_push(&unused, xstrdup(d->mark));
}
int draft_find(int account, const char *mark) {
    int found = 0;
    u64 newest = 0;
    for (int i = 1; mark && *mark && i < m.n_em; i++) {
        const Email *e = email_get(i);
        u64 when;
        if (e && e->account == account && e->flags & F_DRAFT && mark_of(e->message_id, mark, &when) && when >= newest) found = i, newest = when;
    }
    return found;
}
typedef struct { int email; char *was, *is; } Named;
static Vec(Named) named;
const char *draft_file(int email, const char *blob) {
    for (int i = named.n; blob && email && i-- > 0;) if (named.v[i].email == email && str_eq(named.v[i].was, blob)) return named.v[i].is;
    return blob;
}
// The server has it under this name now, whatever was noted before: the same bytes get the same name again, and the version of the draft that held them
// under another one may be gone, for the file was taken out in between (558)
static void named_forget(int account, const char *was) {
    for (int i = named.n; i-- > 0;) {
        const Email *e = email_get(named.v[i].email);
        if (!str_eq(named.v[i].was, was) || (e && e->account != account)) continue;
        free(named.v[i].was), free(named.v[i].is);
        vec_del(&named, i);
    }
}
static bool files_now(int email, Draft *d) {
    bool any = false;
    for (int i = 0; i < d->files.n; i++) {
        const char *is = draft_file(email, d->files.v[i].blob);
        if (is != d->files.v[i].blob) set_str(&d->files.v[i].blob, is), blob_of_now(&d->files.v[i]), any = true;
    }
    return any;
}
static void draft_moved(Draft *d) { // the sender is another account now: what was saved in the old one goes from there
    Open *o = open_find(d->id);
    const Email *e = email_get(o ? o->email : d->draft_email);
    int was = e ? e->account : o ? o->last.account : d->account;
    if (was == d->account) return;
    int before = d->id;
    take_back(was, d->draft_email, before, d->mark, false, d);
    d->draft_email = 0;
    free(d->mark);
    d->mark = NULL;
    draft_name(d);
    d->id = temp_next(); // the old name still means the old one, until its last version is gone
    for (int i = 0; i < uploads.n; i++) if (uploads.v[i]->d == d && uploads.v[i]->id == before) uploads.v[i]->id = d->id;
}
void draft_save(Draft *d) {
    if (!account_of(d->account)) return;
    draft_marks(d);
    draft_moved(d);
    draft_name(d);
    mark_unused(d->mark, true);
    if (!d->id) d->id = temp_next();
    Open *o = open_find(d->id);
    if (!o) {
        o = xcalloc(1, sizeof *o);
        o->id = d->id;
        o->email = email_live(d->draft_email) ? d->draft_email : 0;
        vec_push(&opened, o);
    }
    files_now(o->email, d);
    Email *e = email_get(o->email);
    if (!e) {
        char *ref = temp_ref(d->id);
        e = model_find(d->account, ref); // written before, discarded, and written on
        if (e) email_drop(e);
        e = email_new(d->account, ref, NULL);
        free(ref);
        const Email *r = email_get(d->reply_to_email);
        if (r) email_thread(e, r->thread);
        vec_push(&e->boxes, box_for_role(d->account, ROLE_DRAFTS));
        e->flags = F_DRAFT | F_SEEN;
        o->email = e->id;
        draft_to_email(d, e);
        model_email_ready(e, false);
    } else {
        email_begin(e, true);
        draft_to_email(d, e);
        e->flags |= F_DRAFT;
        email_end(e, true);
        search_index(e);
        touch(CH_BODY);
    }
    d->draft_email = o->email;
    draft_free(&o->last);
    draft_copy(&o->last, d);
    o->dirty = true;
    if (!o->timer) o->timer = loop_timer(1.2, open_send, o);
}
bool drafts_keep(Email *e) {
    for (int i = 0; i < opened.n; i++) {
        if (opened.v[i]->email != e->id || !opened.v[i]->waiting) continue;
        char *ref = temp_ref(opened.v[i]->id);
        email_jid(e, ref); // the new one's name comes with model_put_made
        free(ref);
        return true;
    }
    return false;
}
bool drafts_adopt(Email *e) {
    for (int i = 0; i < opened.n; i++)
        if (opened.v[i]->waiting && opened.v[i]->last.account == e->account && opened.v[i]->email != e->id) {
            u64 when; // one of the same subject from another computer is not ours, and has to be seen
            if (e->message_id && opened.v[i]->last.mark ? mark_of(e->message_id, opened.v[i]->last.mark, &when) : str_eq(opened.v[i]->last.subject, e->subject)) return true;
        }
    return false;
}
typedef struct { int temp; char *why; } Trouble; // by the number of the op
static Vec(Trouble) troubles;
static void trouble_set(int temp, const char *why) {
    int i = 0;
    while (i < troubles.n && troubles.v[i].temp != temp) i++;
    if (i < troubles.n) { after_frame(free, troubles.v[i].why); vec_del(&troubles, i); }
    if (why && temp) vec_push(&troubles, ((Trouble){temp, xstrdup(why)}));
}
void model_draft_news(int account, int temp, DraftNews what, const char *why) {
    Open *o = open_find(temp);
    if (what == DRAFT_DROPPED) { if (o && o->waiting) o->waiting--; return; } // what is wrong with the letter is said until one is saved
    trouble_set(temp, why);
    if (o) letter_say(account_of(account), o->last.subject, why); else account_say(account_of(account), why);
    touch(CH_BODY);
}
const char *draft_trouble(const Draft *d) {
    const Open *o = open_find(d->id);
    const Email *e = email_get(o ? o->email : d->draft_email);
    int was = e && e->jid && *e->jid == '#' ? atoi(e->jid + 1) : 0; // saved in an earlier run, and refused
    for (int i = 0; i < troubles.n; i++) if (troubles.v[i].temp == d->id || (was && troubles.v[i].temp == was)) return troubles.v[i].why;
    return NULL;
}
void drafts_made(int temp, const char *jid) {
    Open *o = open_find(temp);
    int account = o ? o->last.account : 0;
    if (o && o->waiting) o->waiting--;
    trouble_set(temp, NULL);
    char *ref = temp_ref(temp);
    Email *e = o ? email_get(o->email) : NULL;
    for (int i = 0; !e && i < m.accounts.n; i++) { account = m.accounts.v[i]->id; e = model_find(account, ref); }
    free(ref);
    Email *twin = account ? model_find(account, jid) : NULL;
    if (!e || twin == e) { if (twin && !email_live(twin->id)) model_email_ready(twin, false); return; }
    if (twin) email_drop(twin);
    email_jid(e, jid);
    if (!o && !(e->flags & F_DRAFT)) e->body = BODY_NONE, mail_want_body(e->id); // a letter that was let be: its words and files are the server's from now on, sealed ones too. It may be open just now
}
void draft_save_now(const Draft *d) {
    Open *o = open_find(d->id);
    if (o && o->dirty) open_send(o);
}
bool draft_safe(const Draft *d) {
    const Open *o = open_find(d->id);
    const Email *e = email_get(o ? o->email : d->draft_email);
    return m.demo || (e && e->jid && e->jid[0] != '#' && (!o || (!o->dirty && !o->waiting)));
}
void draft_discard(Draft *d) {
    Open *o = open_find(d->id);
    int id = o ? o->email : d->draft_email;
    if (o) open_drop(o);
    if (!email_get(id)) id = draft_find(d->account, d->mark);
    bool any = false;
    for (int i = 1; i < m.n_em; i++) { // after a crash an older version may lie beside it
        Email *e = email_get(i);
        u64 when;
        if (!e || (i != id && !(e->flags & F_DRAFT && e->account == d->account && mark_of(e->message_id, d->mark, &when)))) continue;
        if (!any) { act_begin(); act_hold(); }
        any = true;
        EState s = state_of(e);
        s.gone = true;
        change_email(e, &s);
        state_free(&s);
    }
    if (any) act_end("%s", tr("Threw the draft away"));
    else if (d->mark && !mark_unused(d->mark, false)) draft_goes(d, false); // saved by an earlier run, and not here yet
    draft_free(d);
}
// What was ordered lies with the kernel, and a power cut takes that. So after everything that decides where a letter goes (sent, taken back, sent again,
// let be, encrypted from now on) it is brought to the disk at once. Nobody at the window waits for that, nor for the worker of the account, which may be
// busy with a request for a minute: a thread of its own does it
static pthread_mutex_t disk_lock = PTHREAD_MUTEX_INITIALIZER;
static bool disk_runs, disk_wanted;
static u64 disk_asked, disk_has, disk_lacks; // counted: the orders to bring it there, the last one that was carried out, and the last one in vain
static void *disk_run(void *user) {
    for (;;) {
        pthread_mutex_lock(&disk_lock);
        disk_runs = disk_wanted;
        disk_wanted = false;
        const bool go = disk_runs;
        const u64 when = disk_asked;
        pthread_mutex_unlock(&disk_lock);
        if (!go) return user;
        const bool ok = mail_to_disk();
        pthread_mutex_lock(&disk_lock);
        *(ok ? &disk_has : &disk_lacks) = when;
        pthread_mutex_unlock(&disk_lock);
    }
}
static void disk_soon(void);
u64 mail_certain_when(void) {
    if (!m.demo) disk_soon();
    pthread_mutex_lock(&disk_lock);
    const u64 when = MAX(disk_asked, 1);
    pthread_mutex_unlock(&disk_lock);
    return when;
}
int mail_certain(u64 when) {
    pthread_mutex_lock(&disk_lock);
    const int is = m.demo || disk_has >= when ? 1 : disk_lacks >= when ? -1 : 0;
    const bool again = is < 0 && !disk_runs;
    pthread_mutex_unlock(&disk_lock);
    if (again) disk_soon(); // it is tried again as long as somebody asks
    return is;
}
static void disk_soon(void) {
    pthread_mutex_lock(&disk_lock);
    disk_asked++;
    const bool starts = !disk_runs;
    disk_runs = disk_wanted = true; // one that runs looks again
    pthread_mutex_unlock(&disk_lock);
    if (starts) loop_thread(disk_run, NULL); // until one is to be had the letter is not called certain
}
bool mail_kept_there(const char *kept) { return kept && engine_back_there(kept); }
bool mail_kept_comes(const char *kept) { return !m.demo && engine_back_comes(kept); }
// The letter goes on, and some of its files lie nowhere but in what the server has of it: the order names them, with the name that the copy of each is to have here, by its mark. A copy of
// the letter that is older than the order finds them all the same, and an order given twice means the same copies. d NULL: it does not go on, and nobody needs them
static bool only_there(const Draft *d, int i, int account) { // or as good as that: a file that lies where it was taken from can be written to at any time. Of a small one that came from nowhere the bytes stand in the letter itself
    const OutFile *f = &d->files.v[i];
    return *d->letter && f->blob && *f->blob != '#' && f->mark && !(f->data.n && f->data.n <= DRAFT_DATA && !f->path && !f->was) && (!f->blob_in || f->blob_in == account);
}
static void files_first(const Draft *d, Op *op) {
    Buf b = {0};
    if (d && *d->letter) buf_fmt(&b, "+%s %d", d->letter, d->rev); else buf_str(&b, "-");
    op_word(op, &op->remove, &op->n_remove, b.p);
    for (int i = 0; d && i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        if (!only_there(d, i, op->account)) continue;
        char name[80];
        engine_back_name(d->letter, f->mark, name);
        b.n = 0;
        bool alone = f->cid;
        for (int k = 0; k < i; k++) alone &= !str_eq(d->files.v[k].cid, f->cid);
        buf_fmt(&b, "%s\t%llu\t%s\t%s\t%llu\t%s\t%s", name, (unsigned long long)f->size, f->blob, alone ? f->cid : "", (unsigned long long)f->sum, draft_from(f) && !strpbrk(draft_from(f), "\t\n") ? draft_from(f) : "", f->name ? f->name : "");
        op_word(op, &op->remove, &op->n_remove, b.p);
    }
    buf_free(&b);
}
static void files_kept(Draft *d, int account) { // and so the letter looks for them there
    for (int i = 0; i < d->files.n; i++) {
        OutFile *f = &d->files.v[i];
        char name[80], kept[90];
        if (!only_there(d, i, account) || mail_kept_there(f->kept)) continue;
        engine_back_name(d->letter, f->mark, name);
        snprintf(kept, sizeof kept, "#kept/%s", name);
        set_str(&f->kept, kept);
    }
    engine_back_list(d, false); // before a copy is made
}
static int take_back(int account, int draft_email, int id, const char *mark, bool sealed, Draft *goes_on) { // sealed: because Encrypt is on, which the copy of the letter may not say yet
    Open *o = open_find(id);
    Email *e = email_get(o && o->email ? o->email : draft_email);
    if (!e) e = email_get(draft_find(account, mark));
    if (e && !(e->flags & F_DRAFT)) e = NULL;
    bool unsaved = !e && !o && mark_unused(mark, false);
    int number = temp_next();
    if (e) account = e->account; // where it really lies
    else if (o) account = o->last.account;
    if (o) open_drop(o);
    for (int i = 0; i < uploads.n; i++) { // its files as well
        Upload *u = uploads.v[i];
        if (u->id != id || !id || u->only) continue; // whatever account they go to: a draft in a shared mailbox has them in our own (583)
        u->d = NULL;
        u->taken = number;
        if (!m.demo) engine_upload_stop(u->account, u);
    }
    const bool none = !account_of(account) || (!e && !id && !mark);
    if (sealed && (none || unsaved)) engine_sealed(mark);
    if (none) return 0;
    if (unsaved) return number;
    Op *op = op_new(OP_WITHDRAW, account); // also versions that wait, or are on their way just now
    op->draft_id = id;
    op->name = dup(mark);
    op->temp = number;
    if (e) op_id(op, &op->jids, &op->n, e->account, e->jid);
    if (goes_on) draft_marks(goes_on);
    if (goes_on && !m.demo) engine_letter_open(goes_on->letter);
    files_first(goes_on, op);
    if (goes_on && !m.demo) files_kept(goes_on, account);
    if (sealed) { // in one record: the order alone would let the letter come back without Encrypt, and the word alone would leave its open draft where it is
        char key[60], now[24];
        snprintf(key, sizeof key, SEALED_KEY "%.40s", mark), snprintf(now, sizeof now, "%lld", (long long)time(NULL));
        engine_push_with(op, key, now);
    } else send_op(op);
    if (!m.demo) disk_soon();
    if (!e) return number;
    int gone = e->id;
    email_hide(e, true);
    email_purge(gone);
    return number;
}
void mail_letter_kept(const char *letter, int rev) { if (!m.demo && *letter) engine_letter_kept(letter, rev); }
bool draft_was_sealed(const char *mark) { return mark && !m.demo && engine_was_sealed(mark); }
static int draft_goes(Draft *d, bool goes_on) {
    saved_gone(d);
    int number = take_back(d->account, d->draft_email, d->id, d->mark, d->encrypt && d->mark && !m.demo, goes_on ? d : NULL);
    d->draft_email = d->id = 0;
    free(d->mark);
    d->mark = NULL; // what is saved from here on is another letter to the server
    draft_name(d);
    return number;
}
int draft_take_back(Draft *d) { return draft_goes(d, true); }
int draft_take_back_mark(Draft *d, int account, const char *mark) { return take_back(account, 0, 0, mark, false, d); } // d goes on
static Vec(int) refused;
void draft_not_taken(int number) { vec_push(&refused, number); }
int draft_taken(int number) {
    if (!number || m.demo) return 1;
    for (int i = 0; i < refused.n; i++) if (refused.v[i] == number) return -1;
    for (int i = 0; i < uploads.n; i++) if (uploads.v[i]->taken == number) return 0;
    return !engine_withdrawing(number);
}
// Letters are written as oneself, not as who shares a mailbox with us: from the account that the share belongs to (423)
static int own_account(int account) { const Account *a = account_of(account); return a && a->parent ? a->parent : account; }
static char *identity_for(const Email *e);
static void wishes_of(const Email *e, Draft *d) { // Sign, a receipt, importance, a reminder: switched on in an earlier run, or on another computer (662)
    char *mine = e->headers ? mime_header(e->headers, "X-Fosta-Draft", false) : NULL, *how = e->headers ? mime_header(e->headers, "X-Priority", false) : NULL,
         *back = e->headers ? mime_header(e->headers, "Disposition-Notification-To", false) : NULL;
    const char *remind = mine ? strstr(mine, "remind=") : NULL;
    const i64 at = remind ? strtoll(remind + 7, NULL, 10) : 0;
    d->sign = mine && strstr(mine, "sign");
    d->remind_at = at > clock_now() ? at : 0;
    d->priority = how && *how >= '1' && *how <= '2' ? 1 : how && *how >= '4' && *how <= '5' ? -1 : 0;
    d->ask_receipt = back && *back;
    if (!how && e->headers && (how = mime_header(e->headers, "Importance", false))) d->priority = str_istarts(how, "high") ? 1 : str_istarts(how, "low") ? -1 : 0; // some programs say only this
    free(mine), free(how), free(back);
}
static bool names_first(const char *ids, const char *id) { // "<a@x> <b@x>" as the server's letters have it, "a@x" as our own. A Message-ID stands without < > (1000)
    ids += *ids == '<', id += *id == '<';
    const size_t n = strcspn(id, ">");
    return n && strcspn(ids, "> ") == n && !strncmp(ids, id, n);
}
bool draft_from_email(int id, Draft *out) {
    Email *e = email_get(id);
    if (!e) return false;
    for (int i = 0; i < opened.n; i++) if (opened.v[i]->email == id) { draft_copy(out, &opened.v[i]->last); return true; }
    if (e->body != BODY_READY) mail_want_body(id); // here at once when it was made here
    if (e->body != BODY_READY || e->cut) return false; // cut: what is not here would be gone from it with the next save (765)
    *out = (Draft){.id = temp_next(), .account = e->account, .draft_email = id, .plain = !e->html && e->text, .send_at = e->send_at, .mark = mark_in(e->message_id)};
    out->redirect = out->mark && *out->mark == 'r';
    Account *a = account_of(e->account);
    for (int way = 0; a && e->from.n && !out->identity && way < 2; way++) // two of them may have one address: "Ana", and "Ana, for the choir" (1003)
        for (int i = 0; i < a->identities.n && !out->identity; i++)
            if (str_ieq(a->identities.v[i].email, e->from.v[0].email) && (way || str_eq(a->identities.v[i].name ? a->identities.v[i].name : "", e->from.v[0].name ? e->from.v[0].name : ""))) out->identity = dup(a->identities.v[i].id);
    if (a && a->identities.n && e->from.n && *e->from.v[0].email) out->from = xstrdup(e->from.v[0].email); // written on another computer as somebody we do not know here: that is said, and nobody else takes the place (653)
    addrs_copy(&out->to, &e->to); addrs_copy(&out->cc, &e->cc); addrs_copy(&out->bcc, &e->bcc); addrs_copy(&out->reply_to, &e->reply_to);
    out->subject = xstrdup(e->subject);
    out->html = dup(e->html);
    out->text = !e->html && e->text && e->flowed ? mime_unflow(e->text) : dup(e->text); // its line ends are those of the way, not of who wrote it (762)
    wishes_of(e, out);
    for (int i = 0; i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        OutFile n = {.name = dup(f->name), .type = dup(f->type), .cid = dup(f->cid), .blob = dup(f->blob), .size = f->size, .progress = 1, .blob_in = e->account, .mark = out->mark ? dup(f->mark) : NULL}; // in a draft of another program whatever looks like a mark means nothing
        blob_of_now(&n);
        vec_push(&out->files, n);
    }
    draft_marks(out);
    if (own_account(e->account) != e->account) { // a draft in somebody else's mailbox: gone on with as a letter of our own, and theirs stays as it is
        out->account = own_account(e->account);
        out->draft_email = 0;
        set_str(&out->mark, NULL); set_str(&out->identity, NULL);
        out->identity = identity_for(e);
        set_str(&out->from, NULL);
        addrs_free(&out->reply_to);
        return true;
    }
    // The letter it answers: the newest one before it in its conversation. With a subject of its own a server puts the answer into another one
    const TNode *t = &m.th[e->thread];
    for (int i = 0; i < t->n; i++) {
        const Email *r = m.em[thread_ids(t)[i]];
        if (r != e && !(r->flags & F_DRAFT) && (!e->in_reply_to || (r->message_id && names_first(e->in_reply_to, r->message_id)))) out->reply_to_email = r->id;
    }
    for (int i = 1; e->in_reply_to && !out->reply_to_email && i < m.n_em; i++) {
        const Email *r = email_get(i);
        if (r && !(r->flags & F_DRAFT) && r->account == e->account && r->message_id && names_first(e->in_reply_to, r->message_id)) out->reply_to_email = i;
    }
    return true;
}

// ── The outbox ──────────────────────────────────────────────────
// The engine holds a letter until its time; here is the list of what waits.
typedef struct { int id, temp; Draft d; i64 when; bool filed, sent_off, failed, doubt, old; char *error, *to, *answers, *forwards; int answers_in, forwards_in, shown; bool linked, arrived, undone, itself, begun, partly, there, ordered, words_only; char *as, *own; i64 made, until; int finished; bool behind, looked; } Out; // looked: see open_left; own: its Message-ID, or what that begins with up to the @ (lies_in_sent). until: when it was last written down that it may go: a run that ended after that did not send it, as far as we know (633). ordered: this run has an order for it, or is making one. words_only: an answer to an invitation from an earlier version, whose finished message was not kept (635). begun: it leaves in several parts, and somebody has one; partly: To and Cc have it, only copies for Bcc are in doubt, and shown is the letter that lies in Sent, by its id "as"; there: this run has seen it, so when it is gone somebody has deleted it; finished: the number under which it came into doubt last, by which the engine has its finished message; undone: taken back in the moment the program ended; filed: the person has let it be, and it is on its way into Sent: it waits for nobody any more; shown: its email; linked: that lies in the conversation it answers; arrived: the server's own is here instead; old: from an earlier run, and then the jids of what it answers and forwards, and in which accounts
static Vec(Out *) outbox;
static Out *out_find(int id) { for (int i = 0; i < outbox.n; i++) if (outbox.v[i]->id == id) return outbox.v[i]; return NULL; }
void model_draft_files(int account, int temp, const char *const *names, int n) {
    Open *o = open_find(temp);
    char *ref = temp_ref(temp);
    Email *e = email_get(o ? o->email : model_find(account, ref) ? model_find(account, ref)->id : 0);
    Draft *d = o ? &o->last : NULL;
    free(ref);
    for (int i = 0; !d && i < outbox.n; i++) if (outbox.v[i]->temp == temp) d = &outbox.v[i]->d, keep(KEEP_OUTBOX);
    for (int i = 0; i + 1 < n; i += 2) {
        // The news of a version comes late, and the file has been taken out of the letter since: with the next version that name is gone. Noted now it would be
        // taken for the one that the file gets when it is attached again (558)
        bool held = !d || *names[i] == '#';
        const char *now = e ? draft_file(e->id, names[i]) : names[i];
        for (int k = 0; d && k < d->files.n; k++) held |= str_eq(d->files.v[k].blob, names[i]) || str_eq(d->files.v[k].blob, now);
        for (int k = 0; d && k < d->files.n; k++) if (str_eq(d->files.v[k].blob, names[i])) { set_str(&d->files.v[k].blob, names[i + 1]), blob_of_now(&d->files.v[k]); break; }
        for (int k = 0; e && k < e->files.n; k++) if (str_eq(e->files.v[k].blob, names[i])) { set_str(&e->files.v[k].blob, names[i + 1]); break; }
        if (!e || !held) continue;
        for (int k = 0; k < named.n; k++) if (named.v[k].email == e->id && str_eq(named.v[k].is, names[i])) set_str(&named.v[k].is, names[i + 1]);
        vec_push(&named, ((Named){e->id, xstrdup(names[i]), xstrdup(names[i + 1])}));
    }
    if (e) touch(CH_BODY);
}
static void link_json(JW *w, const char *key, const char *key_in, int email, const char *before, int before_in) {
    const Email *e = email_get(email);
    if (!e && !before) return;
    char *name = e ? mail_name(e) : NULL;
    jw_kstr(w, key, name ? name : before); jw_kint(w, key_in, e ? e->account : before_in);
    free(name);
}
static void out_link(Out *o) { // by now the mailbox is here
    if (!o->d.reply_to_email) o->d.reply_to_email = email_find(o->answers_in, o->answers);
    if (!o->d.forward_email) o->d.forward_email = email_find(o->forwards_in, o->forwards);
}
static void out_unshow(Out *o) {
    Email *e = o->shown > 0 && o->shown < m.n_em ? m.em[o->shown] : NULL;
    if (e && email_local(e)) email_drop(e); // the server's own stays
    o->shown = 0;
}
static void out_free(void *p) {
    Out *o = p;
    draft_free(&o->d);
    free(o->error); free(o->to); free(o->answers); free(o->forwards); free(o->as); free(o->own); free(o);
}
// The person has decided, and it is done; or it has gone. But not before the outbox no longer names it: with the finished message goes the name by which the letter is known in Sent, and
// a run that ends in between would call it doubtful for good, and could not send it again (1071)
typedef struct { int account, temp; } Finished;
static Vec(Finished) finished_over;
int mail_sent_as(int outbox_) { for (int i = 0; i < outbox.n; i++) if (outbox.v[i]->id == outbox_) return outbox.v[i]->temp; return 0; }
static void finished_gone(Out *o) {
    if (o->finished && !m.demo) { vec_push(&finished_over, ((Finished){o->d.account, o->finished})); keep(KEEP_OUTBOX); }
    o->finished = 0;
}
// What the engine has kept of a letter that is over goes when the disk has it for certain that the outbox does not name it any more, and not before: a file is deleted at once, and what was written down just
// before it may still lie in memory. With the power gone in between the letter stands in the outbox again, in doubt, and its file is nowhere (seed 813052041)
typedef struct { Finished finished; char letter[17]; int rev, files; u64 when; } OverSoon; // letter: the sealed copies of its files; "": the finished message
static Vec(OverSoon) over_soon;
static int over_timer;
static void over_look(void *user) {
    if (user) over_timer = 0;
    bool full = false;
    for (int i = 0; i < over_soon.n; i++) {
        OverSoon *o = &over_soon.v[i];
        if (!o->when) o->when = mail_certain_when();
        const int is = mail_certain(o->when);
        full |= is < 0;
        if (is <= 0) continue;
        if (!*o->letter) engine_finished_gone(o->finished.account, o->finished.temp);
        else {
            bool needed = false; // it was sent once more, or as a letter of its own, and they go with that one
            for (int k = 0; k < outbox.n; k++) needed |= draft_has_copies(&outbox.v[k]->d, o->letter);
            if (!needed) engine_back_gone(o->letter, o->rev, o->files);
        }
        vec_del(&over_soon, i), i--;
    }
    if (!over_soon.n) vec_free(&over_soon); else if (!over_timer) over_timer = loop_timer(full ? 2 : .05, over_look, &over_timer);
}
static void over_add(OverSoon o) { // what is done with the outbox now is written down by the next turn of the loop
    vec_push(&over_soon, o);
    if (!over_timer) over_timer = loop_timer(0, over_look, &over_timer);
}
void outbox_over_end(void) { // the program ends: a second for that. What is left the next start clears away, or the days do (notes_over)
    for (const double until = now_s() + 1; over_soon.n && now_s() < until; nanosleep(&(struct timespec){.tv_nsec = 2000000}, NULL)) over_look(NULL);
}
void outbox_written(void) {
    for (int i = 0; i < finished_over.n; i++) over_add((OverSoon){.finished = finished_over.v[i]});
    vec_free(&finished_over);
}
bool outbox_knows(int temp) {
    for (int i = 0; i < outbox.n; i++) if (outbox.v[i]->temp == temp || outbox.v[i]->finished == temp) return true;
    return false;
}
static void out_drop(Out *o) { // outbox_at has given its words away
    for (int i = 0; i < outbox.n; i++) if (outbox.v[i] == o) { vec_del(&outbox, i); break; }
    uploads_leave(&o->d);
    after_frame(out_free, o);
}
// In sight from the first moment. While it waits, or is in doubt, no act_* touches it and no server hears of it ("out:"). One that
// is on its way into Sent is a letter like any other that has not got there yet ("#temp"): what is done with it waits behind it
static void out_show(Out *o) {
    if (o->partly) {
        const Email *e = o->as ? model_find(o->d.account, o->as) : NULL;
        o->there |= e != NULL;
        o->shown = e && email_live(e->id) ? e->id : 0;
        o->linked = true;
        return;
    }
    if (o->shown || o->arrived || !account_of(o->d.account)) return;
    char jid[32];
    if (o->filed) snprintf(jid, sizeof jid, "#%d", o->temp); else snprintf(jid, sizeof jid, "out:%d", o->id);
    out_link(o);
    int box = box_for_role(o->d.account, o->d.send_at ? ROLE_SCHEDULED : ROLE_SENT);
    Email *e = email_new(o->d.account, jid, NULL), *r = email_get(o->d.reply_to_email);
    if (r) email_thread(e, r->thread);
    o->linked = r || !o->answers;
    vec_push(&e->boxes, box);
    draft_to_email(&o->d, e);
    if (o->made) e->date = e->sent = o->made;
    if (o->d.encrypt) e->flags |= F_INSIDE; // what answers it is encrypted, too
    e->send_at = o->d.send_at;
    for (int i = 0; i < e->files.n; i++) if (!e->files.v[i].blob) { // it is not on the server yet
        Buf b = {0};
        buf_fmt(&b, "out:%d:%d", o->id, i);
        e->files.v[i].blob = b.p;
    }
    if (o->filed && !m.demo && !engine_waiting(e)) { email_drop(e); o->arrived = true; return; } // deleted for good before the last run ended
    model_email_ready(e, false);
    o->shown = e->id;
}
bool outbox_blob(const char *blob, BlobFn fn, void *user) {
    int id, i;
    if (!blob || sscanf(blob, "out:%d:%d", &id, &i) != 2) return false;
    const Out *o = out_find(id);
    const OutFile *f = o && i >= 0 && i < o->d.files.n ? &o->d.files.v[i] : NULL;
    if (f && f->data.n) { fn(f->data.p, f->data.n, NULL, user); return true; }
    Buf file = {0};
    char err[256] = "";
    if (!f || !draft_bytes(f, &file)) { if (f && f->path) file_unread(f->path, err); else snprintf(err, sizeof err, "%s", tr("This file cannot be read.")); }
    fn(file.p, file.n, *err ? err : NULL, user);
    buf_free(&file);
    return true;
}
// Sent, and the server's own letter has not come yet: ours stays in its place for so long
typedef struct { int email; i64 made; double until; } Leaving;
static Vec(Leaving) leaving;
static int leave_timer;
static void leaving_over(void *user) {
    (void)user;
    leave_timer = 0;
    for (int i = leaving.n; i-- > 0;) if (now_s() >= leaving.v[i].until) {
        Email *e = email_get(leaving.v[i].email);
        vec_del(&leaving, i);
        if (e) email_drop(e);
    }
    if (leaving.n) leave_timer = loop_timer(5, leaving_over, NULL);
}
static bool same_letter(const Email *a, const Email *b, i64 made) {
    return a && a->account == b->account && b->date >= made - 300 && str_eq(a->subject, b->subject) && a->to.n == b->to.n && (!a->to.n || str_ieq(a->to.v[0].email, b->to.v[0].email));
}
static Ints known_own; // letters of the server's that were known by their name: none of them is somebody else's copy
void outbox_arrived(const Email *e) {
    if (email_local(e) || e->flags & F_DRAFT || !(m.hot[e->id].bits & H_MINE)) return;
    // What waits is known by its Message-ID and by nothing else: two letters about lunch are two letters (529)
    for (int i = 0; i < outbox.n; i++) {
        Out *o = outbox.v[i];
        if (o->filed || o->partly || o->d.account != e->account) continue; // one that is let be takes over the server's id, and keeps what was done with it (drafts_made)
        if (!o->failed) {
            // One for later is the server's by the time its copy is here, and the engine is done with it: that one lies in Scheduled, for the same time
            const bool held = o->d.send_at && email_in_role(e, ROLE_SCHEDULED) && (!e->send_at || llabs(e->send_at - o->d.send_at) < 60) && same_letter(email_get(o->shown), e, o->made);
            if (!held && !engine_goes_by(e->account, o->temp, e->message_id)) continue;
            out_unshow(o);
            o->arrived = true;
            if (o->d.send_at && email_in_role(e, ROLE_SCHEDULED)) o->shown = e->id, o->linked = true; // it waits as before: the letter says when it goes, and can be taken back
            vec_push(&known_own, e->id);
            return;
        }
        // In doubt, and there it lies in Sent, no draft any more: the server puts it there when it has sent it, so it went out after
        // all. Not where copies for Bcc go by the same name. One that was refused stays what it is, whatever comes
        if (!o->doubt || o->begun || (o->d.encrypt && o->d.bcc.n) || !email_in_role(e, ROLE_SENT)) continue;
        if (!engine_goes_by(e->account, o->temp, e->message_id) && !engine_goes_by(e->account, o->finished, e->message_id)) continue;
        out_unshow(o);
        vec_push(&known_own, e->id);
        if (o->d.mark && !o->d.encrypt) draft_take_back_mark(NULL, o->d.account, o->d.mark); // no op will end this letter any more: its older versions among the drafts go here (528)
        model_sent(o->temp, SENT_YES, NULL);
        return;
    }
    // Sent, and only shown until the server's own is here: that one may have another name, for there are servers that give their own
    for (int i = 0; i < leaving.n; i++) {
        Email *was = email_get(leaving.v[i].email);
        if (!same_letter(was, e, leaving.v[i].made)) continue;
        vec_del(&leaving, i);
        email_drop(was);
        return;
    }
}
static bool own_is_here(const Out *o) { // it came before the news that it was sent, and under a name that we do not know
    const Email *was = email_get(o->shown);
    for (int i = m.n_em - 1; was && i > o->shown; i--) {
        const Email *e = email_get(i);
        if (e && !email_local(e) && !(e->flags & F_DRAFT) && m.hot[i].bits & H_MINE && email_in_role(e, ROLE_SENT) && same_letter(was, e, o->made) && !ints_has(known_own.v, known_own.n, i)) return true;
    }
    return false;
}
const Email *model_draft_was(const Draft *d) { // also when it is hidden, for it has become a letter
    const Email *e = d->draft_email > 0 && d->draft_email < m.n_em ? m.em[d->draft_email] : NULL;
    return e && e->flags & F_DRAFT ? e : NULL;
}
// By which name it will lie in Sent. A finished letter brings its own; one that the engine has finished already keeps it (o->finished); any other one gets a new one with each order, as its words may be others
static void out_name(Out *o) {
    size_t n;
    const char *is = sealed_name(o->d.sealed, &n);
    if (o->filed) return;
    if (is) { free(o->own), o->own = xstrndup(is, n); return; }
    if ((o->d.sign || o->d.encrypt) && o->finished && o->own) return;
    u8 rnd[16];
    char hex[33];
    random_bytes(rnd, sizeof rnd);
    for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", rnd[i]);
    set_str(&o->own, hex);
}
static Op *out_order(Out *o) {
    Op *op = op_new(o->filed ? OP_FILED : OP_SEND, o->d.account);
    op->temp = o->temp;
    op->draft = xcalloc(1, sizeof *op->draft);
    draft_copy(op->draft, &o->d);
    draft_lines(op->draft);
    op->draft->send_at = o->filed || o->when > clock_now() ? o->when : 0;
    if (!o->filed && o->d.send_at) op->name = xstrdup("later"); // for a certain time, and not only to have time for an Undo: nobody may send it sooner
    if (o->d.sealed) op->json = xstrdup(o->d.sealed);
    out_name(o);
    if (!o->filed && o->own && !strchr(o->own, '@')) snprintf(op->own, sizeof op->own, "%s", o->own);
    if (o->finished) { char n[16]; snprintf(n, sizeof n, "%d", o->finished); op->parent = xstrdup(n); }
    const Email *from = o->filed && o->d.draft_email > 0 && o->d.draft_email < m.n_em ? m.em[o->d.draft_email] : NULL; // hidden
    if (from && from->flags & F_DRAFT && from->jid && !email_local(from)) op_id(op, &op->jids, &op->n, from->account, from->jid);
    return op;
}
static void out_push(Out *o) { send_op(out_order(o)); }
// The order, and that it is given, are one step on the disk: else a kill in between leaves a letter that goes, and an outbox that calls it doubtful
static void out_push_kept(Out *o) {
    if (m.demo) out_push(o); else keep_with(KEEP_OUTBOX, out_order(o)), disk_soon();
}
// Which letters were sent from here, for whoever finds an old copy of one: written in one with the order. Only so nothing depends on how far the order
// has come: it is forgotten as soon as the letter has gone. "since rev files sent kept"; rev -1: it was taken back; files: pasted ones may not have been
// copied yet; sent, kept: the rev that was sent, and how many of its files the engine has (engine_back_gone)
typedef struct { int rev, files, sent, kept; long long since; int doubt; } Posted; // doubt: it was taken back while nobody knew whether it had gone, and he may not have read that yet
static void posted_key(const char *letter, char out[40]) { snprintf(out, 40, "op-posted/%s", letter); }
static bool posted_get(const char *letter, Posted *p) { // false: nothing is written about it
    char key[40];
    posted_key(letter, key);
    char *s = *letter ? engine_load_blob(key) : NULL;
    Posted is = {0};
    const bool there = s && sscanf(s, "%lld %d %d %d %d %d", &is.since, &is.rev, &is.files, &is.sent, &is.kept, &is.doubt) >= 3;
    if (there) *p = is;
    free(s);
    return there;
}
static void posted_text(Posted p, char out[80]) { snprintf(out, 80, "%lld %d %d %d %d %d", (long long)clock_now(), p.rev, p.files, p.sent, p.kept, p.doubt); }
static void posted_put(const char *letter, Posted p) {
    char key[40], text[80];
    posted_key(letter, key), posted_text(p, text);
    engine_save_blob(key, text);
}
static bool pasted(const Draft *d) { bool any = false; for (int i = 0; i < d->files.n; i++) any |= !d->files.v[i].blob && !draft_at_hand(&d->files.v[i]) && d->files.v[i].data.n; return any; } // a photo that was made of a file is as good as that file, while it is there: see draft_photo_again
static void out_push_posted(Out *o) {
    char key[40], text[80];
    if (m.demo || !*o->d.letter) { out_push(o); return; }
    posted_key(o->d.letter, key), posted_text((Posted){o->d.rev, pasted(&o->d), o->d.rev, o->d.files.n, .doubt = o->behind}, text);
    engine_push_with(out_order(o), key, text);
}
// The power can take one frame of the log and leave those after it: then the outbox has the letter as it was sent last, and the note is still that of a version before, mostly that it was taken back. Who
// believes the note opens a letter that is on its way, and the person sends it once more. Each Send writes both, and the note first
static void posted_mend(const Out *o) {
    Posted p;
    if (m.demo || o->undone || !posted_get(o->d.letter, &p) || MAX(p.rev, p.sent) >= o->d.rev) return;
    bool files = false; // what may lie in the composer's copy only
    for (int i = 0; i < o->d.files.n; i++) { const OutFile *f = &o->d.files.v[i]; files |= !f->blob && !f->path && !f->was; }
    log_msg("the note about a letter in the outbox is older than the letter, and is put right");
    posted_put(o->d.letter, (Posted){.rev = o->d.rev, .files = files, .sent = o->d.rev, .kept = o->d.files.n});
}
static void doubt_read(void *user) { // it has stood there for two seconds: the next start need not say it again
    Posted p;
    if (posted_get(user, &p) && p.doubt) p.rev = MAX(p.rev, -1), p.doubt = 0, posted_put(user, p);
    free(user);
}
static bool by_itself; // the program takes it back, since the open copy has more than the outbox. The person has pressed nothing, and has to be told at the next start as well, should this run end first (893)
static void posted_not(const Out *o, Op *op) { // op: what takes it back, or NULL
    char key[40], text[80];
    Posted p;
    const bool newer = !m.demo && posted_get(o->d.letter, &p) && p.rev > o->d.rev; // a later version goes instead of it, and the note is about that
    posted_key(o->d.letter, key), posted_text((Posted){o->itself ? -2 : -1, 0, o->d.rev, o->d.files.n, .doubt = o->failed && o->doubt}, text);
    if (!newer && o->failed && o->doubt && *o->d.letter && !m.demo) loop_timer(2, doubt_read, xstrdup(o->d.letter));
    if (newer && op) send_op(op);
    else if (newer) {}
    else if (op && *o->d.letter && !m.demo) engine_push_with(op, key, text);
    else if (op) send_op(op);
    else if (*o->d.letter && !m.demo) engine_save_blob(key, text);
    if (!m.demo) disk_soon();
}
bool mail_outbox_has(const char *letter) {
    for (int i = 0; i < outbox.n; i++) if (*letter && str_eq(outbox.v[i]->d.letter, letter)) return true;
    return false;
}
int mail_unsent(const Draft *copy) {
    Posted own; // the last run has taken it back by itself, and ended before that could be read
    if (!m.demo && posted_get(copy->letter, &own) && own.rev == -2 && !own.doubt && copy->rev <= own.sent) return 1;
    for (int i = 0; i < outbox.n; i++) if (*copy->letter && str_eq(outbox.v[i]->d.letter, copy->letter) && copy->rev <= outbox.v[i]->d.rev) return (!outbox.v[i]->undone || outbox.v[i]->itself) && !(outbox.v[i]->failed && outbox.v[i]->doubt);
    Posted p; // taken back in an earlier run, and since then the disk was too full for a copy that says so: this one still is that of the moment when Send was pressed (893)
    return !m.demo && posted_get(copy->letter, &p) && (p.rev == -1 || p.doubt) && copy->rev <= p.sent ? 0 : -1;
}
void mail_posted_whole(const char *letter) {
    Posted p;
    if (m.demo || !posted_get(letter, &p) || !p.files) return;
    p.files = 0;
    posted_put(letter, p);
}
static void back_gone(const Out *o) {
    if (!*o->d.letter || m.demo) return;
    OverSoon x = {.rev = o->d.rev, .files = o->d.files.n};
    snprintf(x.letter, sizeof x.letter, "%s", o->d.letter);
    over_add(x);
}
bool draft_has_copies(const Draft *d, const char *letter) {
    char own[40];
    const int n = snprintf(own, sizeof own, "#kept/back/%.16s/", letter);
    bool is = *letter && str_eq(d->letter, letter);
    for (int i = 0; i < d->files.n && *letter && !is; i++) {
        const OutFile *f = &d->files.v[i];
        is = (f->kept && !strncmp(f->kept, own, (size_t)n)) || (f->blob && !strncmp(f->blob, own, (size_t)n));
    }
    return is;
}
void mail_back_gone(const char *letter) {
    Posted p = {0};
    if (m.demo || !*letter) return;
    for (int i = 0; i < outbox.n; i++) if (draft_has_copies(&outbox.v[i]->d, letter)) return; // also one that an older copy of it was sent as (letter_beside)
    const bool back = posted_get(letter, &p) && p.rev < 0 && p.kept;
    engine_back_gone(letter, back ? p.sent : 0, back ? p.kept : 0);
    if (back) p.kept = 0, posted_put(letter, p);
}
enum { SEALED_MOST = 256 << 20 }; // no server takes a larger one
static bool sealed_there(const char *kept) { return kept && !strstr(kept, "/0/x") && engine_back_there(kept); }
static char *aside_name(const Draft *d, const OutFile *f) { // of the sealed copy of a file, by its bytes as they were when it was attached: whatever lies there by now, its size and its time may be the same. NULL: it is not there, it has not been read yet, or no server takes one so large
    struct stat st;
    if (!f->sum || !f->sha || stat(f->path, &st) || !st.st_size || st.st_size > SEALED_MOST) return NULL;
    Buf b = {0};
    buf_fmt(&b, "#kept/back/%s/0/s%s", d->letter, f->sha);
    return b.p;
}
bool mail_file_sealed(Draft *d, int file) {
    OutFile *f = &d->files.v[file];
    char name[80];
    if (m.demo || !*d->letter || !f->sum) return false;
    for (int rev = d->rev; rev >= 0 && rev > d->rev - 200; rev--) if (engine_back_has(d->letter, rev, file)) {
        kept_back_name(d->letter, rev, file, name);
        free(f->kept);
        Buf b = {0};
        buf_fmt(&b, "#kept/%s", name), f->kept = b.p;
        return true;
    }
    return false;
}
const char *mail_file_aside(Draft *d, int file) {
    OutFile *f = &d->files.v[file];
    if (m.demo || !*d->letter) return NULL;
    if (f->path) { // the server has none yet, or it lies in a version of the draft that is gone by then, and of a letter with Encrypt it never gets one: whoever deletes the original has nothing but this
        char *name = aside_name(d, f);
        if (!name) return NULL;
        if (!f->kept || !str_eq(f->kept, name)) set_str(&f->kept, name);
        free(name);
    } else if (f->blob || mail_kept_there(f->kept) || f->data.n > SEALED_MOST || f->data.n <= (f->was ? 0 : DRAFT_DATA)) return NULL;
    if (sealed_there(f->kept)) return NULL;
    if (!f->kept) { // by its bytes, not by its place: that changes with the files before it. No version has the number 0
        Buf b = {0};
        char sha[44];
        kept_sha(f->data.p, f->data.n, sha);
        buf_fmt(&b, "#kept/back/%s/0/s%s", d->letter, sha);
        f->kept = b.p;
    }
    engine_back_list(d, false);
    return f->kept;
}
bool mail_too_long(const Draft *d) { // the engine has more room than this, see jmap_too_large
    enum { MOST = 14 << 20 }; // all of it: a subject can be as long as the words
    JW w = {0};
    jw_obj(&w); draft_put(&w, d, false); jw_end_obj(&w);
    const bool is = w.b.n > MOST;
    buf_free(&w.b);
    return is;
}
bool mail_file_bare(const OutFile *f) { return !m.demo && f->size && !f->blob && !sealed_there(f->kept) && (f->path ? !f->data.n : f->was && f->data.n > SEALED_MOST); }
bool mail_file_back(Draft *d, int file) {
    OutFile *f = &d->files.v[file];
    const char *at = draft_from(f);
    struct stat st;
    if (m.demo || !at || f->data.n || f->blob || !stat(at, &st) || !sealed_there(f->kept)) return false;
    set_str(&f->path, NULL), set_str(&f->was, NULL), set_str(&f->error, NULL);
    f->blob = f->kept, f->kept = NULL, f->blob_in = d->account, f->progress = 1;
    return true;
}
bool mail_aside_put(const char *name, const void *p, size_t n) { return engine_back_put(name, p, n); } // its name as well: when the letter is called saved the original may go
// A letter comes back with its files. Those that are gone where they were have been copied when it was sent
// made: when it was sent; 0: not known
static void files_back(Draft *d, i64 made) {
    for (int i = 0; i < d->files.n && *d->letter && !m.demo; i++) {
        OutFile *f = &d->files.v[i];
        struct stat st;
        char name[80], kept[90];
        kept_back_name(d->letter, d->rev, i, name);
        snprintf(kept, sizeof kept, "#kept/%s", name);
        draft_photo_again(f);
        const bool known = !f->path && f->was && f->sum; // what it was is known: a file that has been written to since is not it, and the copies are
        const bool here = !stat(f->path ? f->path : f->was ? f->was : "", &st);
        // It is still at hand, and sealed as well: should the next copies not get onto a full disk, this one is there (589). One that is being written may get there yet: it is
        // named if no other one is. Of a file that has been written to since it was sent every copy is an old one
        if (f->data.n ? engine_back_has(d->letter, d->rev, i) || !f->kept : here && (known || (made && st.st_ctime < made)) && engine_back_has(d->letter, d->rev, i)) set_str(&f->kept, kept);
        else if (here && !known && made && st.st_ctime >= made) set_str(&f->kept, NULL);
        if (f->data.n || !f->size || here || (!f->path && f->blob)) continue;
        set_str(&f->path, NULL);
        if (f->blob && !d->sign && !d->encrypt) continue; // the server has it. Of one that went out finished the open draft is gone, and its files with it
        set_str(&f->blob, kept);
        f->blob_in = d->account, f->progress = 1;
    }
}
// The same for a copy that the composer left when it was sent: it has the paths only. No other version: a file that was exchanged since would go under
// the name of the other one
void mail_files_back(Draft *copy) {
    Posted p;
    if (m.demo) return;
    engine_back_list(copy, false); // it is still wanted, however old it is
    for (int i = 0; i < copy->files.n; i++) mail_file_back(copy, i);
    if (posted_get(copy->letter, &p) && p.rev < 0 && p.sent == copy->rev && p.kept == copy->files.n) files_back(copy, 0);
}
static void out_over(Out *o) { // brought back by an earlier run that ended too soon, here and in the composer
    out_unshow(o);
    finished_gone(o);
    out_drop(o);
    keep(KEEP_OUTBOX);
    touch(CH_OUTBOX);
}
static bool same_as(const Draft *a, const Draft *b) { return *a->letter && *b->letter ? str_eq(a->letter, b->letter) : a->mark && str_eq(a->mark, b->mark); } // by the mark only what an earlier version of the program has written
static void say_doubt(int account, const Draft *d) { letter_say(account_of(account), d->subject, tr("The connection broke while this letter was being sent, and Fosta cannot tell whether it arrived. Ask the recipient before you send it again.")); } // the outbox said it, and has nothing of it any more (623, 632)
// Undo on a full disk: the later words are in the outbox, and the bytes of a file only in an older copy of the composer's, for neither its next copy nor the
// engine's sealed one could be written (589). By the sum it is certain that they are of the same file
int mail_posted_join(Draft *copy) {
    Out *o = NULL;
    Posted p = {0};
    for (int i = 0; i < outbox.n && !m.demo && *copy->letter; i++) if (str_eq(outbox.v[i]->d.letter, copy->letter)) o = outbox.v[i];
    if (!o || copy->rev >= o->d.rev || (!o->undone && (!posted_get(copy->letter, &p) || !p.files))) return 0; // not undone, and all of it is written: it goes
    int from[64];
    const int n = MIN(o->d.files.n, COUNT(from));
    bool any = false;
    for (int i = 0; i < n; i++) {
        const OutFile *f = &o->d.files.v[i];
        from[i] = -1;
        for (int k = 0; k < copy->files.n && from[i] < 0 && f->sum && !f->data.n; k++) if (copy->files.v[k].data.n == f->size && draft_sum(&copy->files.v[k]) == f->sum) from[i] = k;
        any |= from[i] >= 0;
    }
    Draft d;
    const int doubt = !o->undone && o->failed && o->doubt ? o->d.account : 0;
    by_itself = true;
    const bool back = any && mail_unsend(o->id, &d);
    by_itself = false;
    if (!back) return 0;
    if (doubt) say_doubt(doubt, &d);
    for (int i = 0; i < n; i++) {
        if (from[i] < 0) continue;
        OutFile *f = &d.files.v[i];
        const Buf *b = &copy->files.v[from[i]].data;
        buf_add(&f->data, b->p, b->n); // added, not moved: the same file may be in it twice
        set_str(&f->blob, NULL);
        f->blob_in = 0, f->progress = 0;
    }
    d.send_at = 0;
    draft_free(copy);
    *copy = d;
    return mail_taken_back();
}
bool mail_posted(const Draft *copy) {
    Out *o = NULL;
    for (int i = 0; i < outbox.n && !m.demo; i++) {
        const Draft *d = &outbox.v[i]->d;
        if (same_as(d, copy)) o = outbox.v[i];
    }
    if (o && o->undone && copy->rev >= o->d.rev) {
        Posted was = {.rev = -1, .sent = o->d.rev, .kept = o->d.files.n};
        posted_get(copy->letter, &was);
        // The end came between the two: here it is called taken back, and the note still says sent. By the note alone, once this is out of the outbox, the next start would throw the only copy away
        const bool lags = was.rev >= 0 && was.rev <= o->d.rev;
        if (lags) was.rev = o->itself ? -2 : -1, was.sent = o->d.rev, was.kept = o->d.files.n;
        if (lags && !o->doubt) posted_put(copy->letter, was);
        if (o->doubt) was.doubt = 1, posted_put(copy->letter, was), say_doubt(copy->account, copy), loop_timer(2, doubt_read, xstrdup(copy->letter));
        out_over(o);
        return false;
    } // its mark may be an older one than the copy's: Encrypt gives a new one
    if (o && o->undone) return true;
    Posted p = {.rev = o ? o->d.rev : 0, .files = o && pasted(copy)}; // an earlier version of the program has written nothing about it
    if (m.demo || (!posted_get(copy->letter, &p) && !o)) return false;
    if (p.rev < 0 && p.doubt) say_doubt(copy->account, copy), loop_timer(2, doubt_read, xstrdup(copy->letter)); // the run before this one ended right after that
    if (p.rev < 0) return false;
    const bool newer = copy->rev > p.rev; // it had been taken back, and more was written
    if (!newer && (!p.files || (o && copy->rev < o->d.rev))) return true; // an older one has nothing that the outbox lacks (mail_posted_join)
    const int from = o && o->failed && o->doubt ? o->d.account : 0;
    by_itself = true;
    const bool back = o && mail_unsend(o->id, NULL);
    by_itself = false;
    if (back) mail_have_again(mail_taken_back()); // this copy is on the disk
    if (back && from) say_doubt(from, copy);
    return !back && !newer;
}
static void hide_draft(const Draft *d, bool hide) {
    Email *e = d->draft_email > 0 && d->draft_email < m.n_em ? m.em[d->draft_email] : NULL;
    if (e && e->flags & F_DRAFT) email_hide(e, hide);
}
bool outbox_hides(const Email *e) { // it was hidden when the letter was sent, and comes again with every change on the server (another conversation, say), and with a new start. The same for the copy that was made there to be sent. Seen in Drafts it would be opened and sent once more (1019)
    for (int i = 0; i < outbox.n; i++) {
        Out *o = outbox.v[i];
        u64 when;
        if (o->undone || o->d.account != e->account) continue;
        if (o->d.draft_email == e->id || engine_goes_by(e->account, o->temp, e->message_id) || (o->finished && engine_goes_by(e->account, o->finished, e->message_id))) return true;
        if (!o->d.mark || !e->message_id || !mark_of(e->message_id, o->d.mark, &when)) continue;
        if (!o->d.draft_email) o->d.draft_email = e->id; // taken back it shows again, and goes when the letter has gone
        return true;
    }
    return false;
}
static void undone_gone(const Draft *d);
static bool sends_behind; // an earlier answer may be out: that is noted in one with the order
int mail_send(const Draft *d, double undo_seconds) {
    if (!account_of(d->account)) return 0;
    Out *o = xcalloc(1, sizeof *o);
    i64 now = clock_now();
    draft_copy(&o->d, d);
    draft_marks(&o->d);
    const Identity *me = draft_sender(d);
    if (me) set_str(&o->d.identity, me->id), set_str(&o->d.from, me->email); // so the engine knows whom to look for
    if (o->d.send_at && o->d.send_at <= now) o->d.send_at = 0;
    if (!o->d.id) o->d.id = temp_next();
    o->id = o->temp = temp_next();
    o->made = now;
    o->ordered = true, o->behind = sends_behind;
    o->when = o->d.send_at ? o->d.send_at : now + (i64)CLAMP(undo_seconds, 0, 120);
    Buf to = {0};
    addrs_format(d->to.n ? &d->to : d->cc.n ? &d->cc : &d->bcc, true, &to);
    o->to = to.p ? to.p : xstrdup("");
    Open *op = open_find(o->d.id);
    files_now(op ? op->email : o->d.draft_email, &o->d);
    draft_moved(&o->d);
    d = &o->d;
    // The draft has become a letter
    op = open_find(d->id);
    if (op) { if (!o->d.draft_email) o->d.draft_email = op->email; open_drop(op); }
    hide_draft(&o->d, true);
    vec_push(&outbox, o);
    people_wrote(&d->to); people_wrote(&d->cc); people_wrote(&d->bcc);
    if (d->remind_at > now) remind_add(d->account, d->subject ? d->subject : "", d->to.n ? d->to.v[0].email : "", o->when, d->remind_at);
    Posted p = {0};
    struct stat st;
    if (!m.demo) posted_get(d->letter, &p);
    for (int i = 0; i < o->d.files.n; i++) { // the older copy is one of this file only if nobody has written to it since
        OutFile *f = &o->d.files.v[i];
        if (!f->path || !f->kept) continue;
        const char *of = strstr(f->kept, "/0/"); // that of mail_file_aside says by itself which one it is; by a number, of an earlier version of the program: see draft_is
        char *name = of ? aside_name(d, f) : NULL;
        if (of ? name && !str_eq(name, f->kept) && !(of[3] >= '0' && of[3] <= '9') : stat(f->path, &st) || st.st_ctime >= p.since) set_str(&f->kept, NULL);
        free(name);
    }
    if (!m.demo) engine_back_list(d, true);
    mail_letter_kept(d->letter, INT_MAX); // before the order to send it, and so on the disk whenever that is: what was saved of it in the open may go, also when the composer's word comes too late
    out_push_posted(o);
    undone_gone(d); // it was taken back a moment ago, and that version is over: the next start must not call it "not sent"
    out_show(o);
    keep(KEEP_OUTBOX);
    keep_now();
    if (!m.demo) disk_soon();
    touch(CH_OUTBOX);
    return o->id;
}
// It waits for the connection, and can be taken back as long as it does. That the account has none says little: the line may be back, and
// the letter on it already, while the account is still finding out what is new. So the engine is asked about this very letter (522)
static bool out_offline(const Out *o) { const Account *a = account_of(o->d.account); return !m.demo && a && a->state != ACC_OK && !engine_on_the_way(o->d.account, o->temp); }
// Letters that were taken back. The composer has them again, but its copy reaches the disk a moment later, and the engine
// forgets them at once. So they are kept here until that copy is written, however long a full disk takes: whenever the program ends, the words are somewhere
typedef struct { char *json, *mark, letter[17]; int number, account, finished; } Undone; // finished: see Out; the letter may come back at the next start, in doubt as before
static Vec(Undone) undone;
static int undone_last; // see mail_taken_back
static const Out *undone_now; // is being taken back: written down as that, and no longer as one that waits
static void out_json(JW *w, const Out *o, bool taken);
static void undone_drop(int i) {
    Undone u = undone.v[i];
    vec_del(&undone, i);
    free(u.json); free(u.mark);
    keep(KEEP_OUTBOX);
    if (u.finished) keep_now(), engine_finished_gone(u.account, u.finished); // in this order: the outbox does not name what is gone
}
static void undone_keep(const Out *o) {
    JW w = {0};
    out_json(&w, o, true);
    Undone u = {.number = ++undone_last, .json = w.b.p, .mark = dup(o->d.mark), .account = o->d.account, .finished = o->finished};
    snprintf(u.letter, sizeof u.letter, "%s", o->d.letter);
    vec_push(&undone, u);
    undone_now = o;
    keep(KEEP_OUTBOX);
    keep_now(); // before the engine is told: from then on it may be nowhere else
    undone_now = NULL;
}
static void undone_gone(const Draft *d) { // it is sent again: every earlier time is over
    for (int i = undone.n; i-- > 0;) if (*d->letter && *undone.v[i].letter ? str_eq(undone.v[i].letter, d->letter) : d->mark && str_eq(undone.v[i].mark, d->mark)) undone_drop(i);
    for (int i = outbox.n; i-- > 0;) if (outbox.v[i]->undone && same_as(&outbox.v[i]->d, d)) out_over(outbox.v[i]);
}
int mail_taken_back(void) { return undone_last; }
void mail_have_again(int taken_back) { for (int i = undone.n; i-- > 0;) if (undone.v[i].number == taken_back) undone_drop(i); }
static struct { int temp; char *subject; } back_named[8]; // the last ones, by the number of the order: whether they could be called off is heard later (681)
static int next_named;
static void taken_note(int temp, const char *subject) {
    back_named[next_named].temp = temp;
    set_str(&back_named[next_named].subject, subject ? subject : "");
    next_named = (next_named + 1) % COUNT(back_named);
}
const char *taken_subject(int temp) {
    for (int i = 0; i < COUNT(back_named); i++) if (temp && back_named[i].temp == temp) return back_named[i].subject;
    return NULL;
}
static TakenBack unsend_no;
static const char *unsend_rests; // why
static bool out_rests(const Out *o);
static const char *copies_wait;
const char *mail_unsend_why(void) {
    return unsend_rests ? tr(unsend_rests) : unsend_no == TAKEN_NO_LINE ? tr("The server has this letter and will send it at its time. Without a connection it cannot be taken back.")
         : unsend_no == TAKEN_TOO_LATE ? tr("It is just being sent, and cannot be taken back any more.") : tr("Too late: the letter has been sent.");
}
void mail_unsend_unsure(const Draft *d, bool full) {
    letter_say(account_of(d->account), d->subject, !full ? tr("Fosta called this letter off, but the disk is slow and has not noted it yet. Keep Fosta open for a while, or the letter may still be sent.") : tr("You took this letter back, but the disk is full and cannot note it. Keep Fosta open until there is room, or the letter may still be sent."));
}
static void unsend_out(Out *o, Draft *out);
bool mail_unsend(int id, Draft *out) {
    Out *o = out_find(id);
    unsend_no = o && !o->sent_off && !o->filed && !o->failed && !o->partly ? TAKEN_TOO_LATE : TAKEN; // it is on its way, and nobody knows yet whether it gets there (560)
    unsend_rests = o && !by_itself && out_rests(o) ? copies_wait : NULL;
    if (unsend_rests) return false;
    if (o && (o->partly || (o->begun && (o->doubt || !o->failed)))) return false; // somebody has it, and the rest goes too
    if (!o || o->sent_off || o->filed || (!o->failed && o->when <= clock_now() && !out_offline(o))) return false;
    TakenBack how = m.demo || o->failed ? TAKEN : engine_take_back(o->d.account, o->temp); // decided here, against the thread that sends
    if (how != TAKEN) { unsend_no = how; return false; }
    unsend_out(o, out);
    return true;
}
int mail_send_instead(const Draft *d, bool *after) {
    Vec(int) back = {0};
    if (!account_of(d->account)) return 0;
    for (int i = 0; i < outbox.n; i++) {
        const Out *o = outbox.v[i];
        if (!str_eq(o->d.letter, d->letter) || o->undone || o->filed || o->sent_off) continue;
        // Whatever the clock and the account say: as long as the engine has not begun with it, it does not go. What it has begun goes first (jmap_ops.c, waits)
        if (!o->partly && !(o->begun && (o->doubt || !o->failed)) && (m.demo || o->failed || engine_take_back(o->d.account, o->temp) == TAKEN)) vec_push(&back, o->id);
        else *after = true;
        *after |= o->doubt;
    }
    sends_behind = *after;
    const int id = mail_send(d, 0); // if the end comes here, the next start finds by its note that the others are older, and that one may be out (undone_once)
    sends_behind = false;
    if (*after && !m.demo) loop_timer(2, doubt_read, xstrdup(d->letter)); // the calendar says it now
    for (int i = 0; i < back.n; i++) { unsend_out(out_find(back.v[i]), NULL); mail_have_again(mail_taken_back()); } // nobody wants them back
    vec_free(&back);
    return id;
}
static void unsend_out(Out *o, Draft *out) {
    o->itself = by_itself && (!o->undone || o->itself); // he had taken it back himself, and only the copy of it is brought together with that now: then nobody tells him at the next start that the program did it (878048012)
    if (!m.demo) undone_keep(o), o->finished = 0;
    Op *op = o->failed ? NULL : op_new(OP_UNSEND, o->d.account);
    if (op) op->temp = o->temp, taken_note(o->temp, o->d.subject), draft_marks(&o->d), files_first(&o->d, op);
    if (op && o->d.send_at) op->name = xstrdup("later");
    posted_not(o, op);
    out_unshow(o);
    hide_draft(&o->d, false);
    if (o->d.remind_at) remind_forget(o->d.account, o->d.subject ? o->d.subject : "", o->when);
    out_link(o);
    finished_gone(o);
    if (out) { *out = o->d; o->d = (Draft){0}; set_str(&out->sealed, NULL); files_back(out, o->made); } // moved, not copied: attachments can be large
    out_drop(o);
    keep(KEEP_OUTBOX);
    touch(CH_OUTBOX);
}
// It can go as it is. The finished message of one that is signed or encrypted is in memory only, or, once it is in doubt, with the engine (finished): after a new start
// it is gone, and only the composer can make another. Then it is taken back, and nothing offers to try it again (581)
// One that is finished and neither, as an answer to an invitation, has its message in the outbox: it hides nothing, and without it only the words would go (635)
// Of one that has reached the others only the engine knows who is left: without that it would go to all of them again (593)
static bool out_rests(const Out *o) { return copies_wait && o->undone && *o->d.letter && *o->d.letter != ANSWER_NAME && !m.demo; }
void outbox_copies_wait(const char *why) {
    const bool news = !copies_wait != !why;
    copies_wait = why;
    if (news) touch(CH_OUTBOX);
}
static bool out_again(const Out *o) { return o->failed && !out_rests(o) && (o->partly ? o->finished != 0 : m.demo || o->d.sealed || (!o->words_only && (!(o->d.sign || o->d.encrypt) || o->finished))); }
const char *outbox_message(int id) { const Out *o = out_find(id); return o && !o->filed && !o->d.sign && !o->d.encrypt ? o->d.sealed : NULL; }
static OutItem out_item(const Out *o) {
    int state = o->failed ? 2 : o->when <= clock_now() ? 1 : o->d.send_at ? 3 : 0;
    return (OutItem){o->id, o->d.subject && *o->d.subject ? o->d.subject : tr("(no subject)"), o->to, o->when, state, o->error, o->shown, out_offline(o), o->failed && (o->doubt || o->partly), o->partly || (o->begun && (o->doubt || !o->failed)), out_again(o), o->partly, out_rests(o)};
}
OutItem outbox_last(const char *letter, int before) {
    const Out *last = NULL, *than = before ? out_find(before) : NULL;
    for (int i = 0; i < outbox.n; i++) {
        const Out *o = outbox.v[i];
        if (!o->filed && !o->undone && str_eq(o->d.letter, letter) && (!than || o->d.rev < than->d.rev) && (!last || o->d.rev >= last->d.rev)) last = o;
    }
    return last ? out_item(last) : (OutItem){0};
}
int mail_next_rev(const char *letter) {
    Posted p;
    int rev = !m.demo && posted_get(letter, &p) ? MAX(p.rev, p.sent) : 0;
    for (int i = 0; i < outbox.n; i++) if (str_eq(outbox.v[i]->d.letter, letter)) rev = MAX(rev, outbox.v[i]->d.rev);
    return rev + 1;
}
int outbox_count(void) {
    int n = 0;
    for (int i = 0; i < outbox.n; i++) n += !outbox.v[i]->filed;
    return n;
}
OutItem outbox_at(int at) {
    for (int i = 0; at >= 0 && i < outbox.n; i++) if (!outbox.v[i]->filed && !at--) return out_item(outbox.v[i]);
    return (OutItem){0};
}
OutItem outbox_copies(int email) {
    for (int i = 0; email > 0 && i < outbox.n; i++) if (outbox.v[i]->shown == email && outbox.v[i]->partly) return out_item(outbox.v[i]);
    return (OutItem){0};
}
OutItem outbox_for(int email) {
    for (int i = 0; email > 0 && i < outbox.n; i++) if (outbox.v[i]->shown == email && !outbox.v[i]->filed && !outbox.v[i]->partly) {
        const Email *e = email_get(email);
        if (e && !email_local(e) && !outbox.v[i]->failed && !email_in_role(e, ROLE_SCHEDULED)) break; // another computer took it from among the scheduled ones
        return out_item(outbox.v[i]);
    }
    return (OutItem){0};
}
void outbox_retry(int id) {
    Out *o = out_find(id);
    if (!o || !out_again(o)) return;
    o->failed = o->doubt = false;
    set_str(&o->error, NULL);
    o->temp = temp_next();
    o->ordered = true;
    o->when = clock_now();
    o->d.send_at = 0;
    out_link(o);
    if (o->undone && *o->d.letter && !m.demo) { // it had been taken back, and now it goes after all
        posted_put(o->d.letter, (Posted){o->d.rev, 0, o->d.rev, o->d.files.n});
    }
    o->undone = false;
    out_push_kept(o);
    touch(CH_OUTBOX);
}
static void out_marks(Out *o) { // what goes with a letter that has reached To and Cc
    out_link(o);
    Email *draft = o->d.draft_email > 0 && o->d.draft_email < m.n_em ? m.em[o->d.draft_email] : NULL;
    if (draft && !email_live(draft->id)) email_drop(draft);
    Email *of[] = {email_get(o->d.reply_to_email), email_get(o->d.forward_email)};
    for (int i = 0; i < 2; i++) { // the engine tells the server
        if (!of[i]) continue;
        if (of[i]->account != o->d.account) { // sent from another account: that one's server knows nothing of it
            EState s = state_of(of[i]);
            s.flags |= i ? F_FORWARDED : F_ANSWERED;
            change_email(of[i], &s);
            state_free(&s);
            continue;
        }
        email_begin(of[i], true);
        of[i]->flags |= i ? F_FORWARDED : F_ANSWERED;
        email_end(of[i], true);
    }
}
static void out_forget(Out *o) { // it lies in Sent already
    out_marks(o);
    back_gone(o);
    Undone u = {.account = o->d.account, .finished = o->finished};
    out_drop(o);
    keep(KEEP_OUTBOX);
    keep_now(); // then what the engine keeps for it: the outbox does not name what is gone
    if (u.finished && !m.demo) engine_finished_gone(u.account, u.finished);
    if (!m.demo) disk_soon();
    touch(CH_EMAILS);
    touch(CH_OUTBOX);
}
static bool goes_with(int account, int id) { const Account *a = account_of(account); return account == id || (a && a->parent == id); } // what others share through it goes, too
static bool held_there(const Email *e) { return e && !email_local(e) && e->send_at > clock_now() && email_in_role(e, ROLE_SCHEDULED); } // the server has it, and sends it at its time, whatever becomes of us
int account_held(int id) {
    int k = 0;
    for (int i = 1; i < m.n_em; i++) k += held_there(email_get(i)) && goes_with(m.em[i]->account, id);
    return k;
}
int account_unsent(int id, const int *open, int n) {
    int k = 0;
    for (int i = 0; i < outbox.n; i++) k += goes_with(outbox.v[i]->d.account, id) && !outbox.v[i]->filed && !outbox.v[i]->partly && !held_there(email_get(outbox.v[i]->shown));
    for (int i = 1; i < m.n_em; i++) {
        const Email *e = email_get(i);
        if (!e || !goes_with(e->account, id) || !(e->flags & F_DRAFT) || str_starts(e->jid, "out:") || ints_has(open, n, i)) continue;
        bool here = *e->jid == '#';
        for (int j = 0; j < opened.n && !here; j++) here = opened.v[j]->email == i && (opened.v[j]->dirty || opened.v[j]->waiting);
        k += here;
    }
    return k;
}
void outbox_account_gone(int id) { // the person has been told (account_unsent)
    bool any = false;
    for (int i = outbox.n; i-- > 0;) {
        Out *o = outbox.v[i];
        if (!goes_with(o->d.account, id)) continue;
        if (o->d.remind_at) remind_forget(o->d.account, o->d.subject ? o->d.subject : "", o->when);
        out_unshow(o);
        finished_gone(o);
        back_gone(o);
        out_drop(o);
        any = true;
    }
    if (any) keep(KEEP_OUTBOX), keep_now(), touch(CH_OUTBOX); // now: that the account is removed is forgotten as soon as its mail is gone
}
void outbox_let_be(int id) {
    Out *o = out_find(id);
    if (!o || !o->failed || !(o->doubt || o->partly) || out_rests(o)) return;
    if (o->partly) { out_forget(o); return; }
    o->failed = o->doubt = false;
    o->filed = true;
    set_str(&o->error, NULL);
    o->d.send_at = 0;
    out_link(o);
    if (!o->d.draft_email) o->d.draft_email = draft_find(o->d.account, o->d.mark); // after a restart
    hide_draft(&o->d, true);
    if (!m.demo && *o->d.letter) posted_put(o->d.letter, (Posted){o->d.rev, 0, o->d.rev, o->d.files.n}); // it had perhaps been taken back a moment before the last run ended, and an old copy of it would open beside the one in Sent (1107)
    out_push_kept(o); // by the number it was sent under: the engine has kept its name
    Email *e = email_get(o->shown);
    char *ref = temp_ref(o->temp);
    if (e) email_jid(e, ref);
    free(ref);
    touch(CH_EMAILS);
    touch(CH_OUTBOX);
}
void model_temp_used(int temp) { if (temp >= temp_last && temp < 0x7FFFFFF0) temp_last = temp; }
// Taken back, sent again or taken back once more, and then the end came: what was kept of it for the first time is that of an older version by now
// Of an answer the older version may still wait as if it were wanted: the end came before it was taken back. The order for the later one was written in one with its note, so by that it is certain
static Vec(int) outdated; // the orders of those: the engine asks about them before it begins (model_undone), and then they are called off (model_outgoing)
static bool out_dated(int temp) { for (int i = 0; i < outdated.n; i++) if (outdated.v[i] == temp) return true; return false; }
static void undone_once(void);
static int undone_timer;
static void undone_later(void *user) { (void)user; undone_timer = 0; undone_once(); keep(KEEP_OUTBOX); }
static void say_behind(Out *o) { // o: the later one. At the start the outbox is read before there are accounts, and it is their window that says it: until then, and until it was read, it is noted
    if (o->behind) return;
    Posted p;
    if (!m.demo && posted_get(o->d.letter, &p) && p.rev == o->d.rev && !p.doubt) p.doubt = 1, posted_put(o->d.letter, p);
    if (!account_of(o->d.account)) { if (!undone_timer) undone_timer = loop_timer(.5, undone_later, NULL); return; }
    o->behind = true;
    letter_say(account_of(o->d.account), o->d.subject, tr("Your earlier answer may have gone out already. This one goes after it, and it is the one that counts."));
    if (!m.demo) loop_timer(2, doubt_read, xstrdup(o->d.letter));
}
static void undone_once(void) {
    for (int i = outbox.n; i-- > 0;) {
        Out *o = outbox.v[i];
        Posted p;
        bool old = *o->d.letter == ANSWER_NAME && !m.demo && o->old && !o->undone && !o->failed && !o->begun && !o->partly && !o->filed && !o->sent_off && !out_dated(o->temp) && posted_get(o->d.letter, &p) && p.rev > o->d.rev; // out_dated: it could not be called off any more
        // Two that an earlier version left have no number that says which is later: that is the one that was ordered later
        Out *later = NULL;
        for (int j = 0; j < outbox.n && *o->d.letter == ANSWER_NAME && o->old && !o->undone && !o->filed && !o->sent_off; j++) {
            Out *x = outbox.v[j];
            if (x != o && !x->undone && str_eq(x->d.letter, o->d.letter) && (x->d.rev != o->d.rev ? x->d.rev > o->d.rev : x->temp > o->temp)) later = x;
        }
        if (later && !old && !out_dated(o->temp)) {
            const bool over = o->failed && o->doubt; // nothing of it goes any more, and nobody sends it once more after the later one
            old = !o->begun && !o->partly && (over || !o->doubt) && (!o->ordered || m.demo || o->failed || engine_take_back(o->d.account, o->temp) == TAKEN);
            if (old && o->ordered && !o->failed && !m.demo) { Op *op = op_new(OP_UNSEND, o->d.account); op->temp = o->temp; send_op(op); } // its order was told already (model_outgoing)
            if (!old || over) say_behind(later);
        }
        if (*o->d.letter == ANSWER_NAME && !m.demo && o->old && !o->undone && posted_get(o->d.letter, &p) && p.doubt && p.rev == o->d.rev) say_behind(o); // the last run ended before that was read
        for (int j = 0; j < outbox.n && o->undone && *o->d.letter; j++) {
            const Out *x = outbox.v[j];
            if (x != o && str_eq(x->d.letter, o->d.letter)) old |= x->d.rev != o->d.rev ? x->d.rev > o->d.rev : !x->undone || j > i;
        }
        if (!old) continue;
        vec_push(&outdated, o->temp);
        out_unshow(o);
        finished_gone(o);
        out_drop(o);
        keep(KEEP_OUTBOX);
    }
}
// Taken back, written on, and saved among the drafts; but the disk was full, and has neither a copy of the later words nor that this one is over, or not even that it was taken back. So it stands here still, and is older than the draft.
// Under the mark of that one it would take its place as soon as it is opened, and take it away as soon as it is sent: it is a letter of its own from here on (mark_beside), and that is said
static void out_older(Out *o) {
    Draft *d = &o->d;
    char *newer = !m.demo && d->mark && draft_saved_rev(d->letter) > d->rev && !saved_same(d) ? draft_saved_mark(d->letter) : NULL, *own = newer ? mark_beside(newer, d->rev) : NULL;
    if (newer && str_eq(newer, d->mark)) free(d->mark), d->mark = xstrdup(own), d->id = 0;
    const char *say = tr("A newer version of this letter is in Drafts.");
    if (own && str_eq(own, d->mark) && o->error && !strstr(o->error, say)) {
        Buf both = {0};
        buf_fmt(&both, "%s %s", o->error, say);
        free(o->error), o->error = both.p;
    }
    free(newer), free(own);
}
void model_called_off(int temp) { // as it would have been read (outbox_load): so an open copy of the letter and this one know each other (585)
    for (int i = 0; i < outbox.n; i++) {
        Out *o = outbox.v[i];
        if (o->temp != temp || o->undone) continue;
        o->undone = o->failed = true;
        set_str(&o->error, tr("You took this letter back, and Fosta closed right after that. It was not sent."));
        out_older(o);
        undone_once(); // o may be gone
        keep(KEEP_OUTBOX);
        touch(CH_OUTBOX);
        return;
    }
}
void model_no_account(int temp) {
    for (int i = 0; i < outbox.n; i++) {
        Out *o = outbox.v[i];
        if (o->temp != temp) continue;
        out_unshow(o);
        o->d.account = 0; // the number may be another one's by now, and "Send again" would send it as somebody else
        set_str(&o->d.identity, NULL);
        keep(KEEP_OUTBOX);
        touch(CH_OUTBOX);
    }
}
bool model_undone(int temp) {
    for (int i = 0; i < outbox.n; i++) if (outbox.v[i]->temp == temp) return outbox.v[i]->undone;
    return out_dated(temp);
}
void model_outgoing(int account, int temp, const Draft *d, i64 made, i64 when, const char *answers, const char *forwards) {
    Posted p;
    const bool over = out_dated(temp) || (posted_get(d->letter, &p) && p.rev != d->rev); // it was taken back, or sent again since in a later version
    for (int i = 0; i < outbox.n; i++) {
        if (outbox.v[i]->temp != temp) continue;
        outbox.v[i]->ordered = true;
        if (!outbox.v[i]->d.sealed && d->sealed) outbox.v[i]->d.sealed = xstrdup(d->sealed), outbox.v[i]->words_only = false, keep(KEEP_OUTBOX);
        if (!outbox.v[i]->undone) return;
        Op *op = op_new(OP_UNSEND, account); // taken back, and the order had not reached the engine's queue yet
        op->temp = temp, taken_note(temp, d->subject), files_first(d, op);
        if (over) send_op(op); // the note is there, or that of a later version
        else posted_not(outbox.v[i], op); // with the note, which is not there either: by that the letter finds its files again (569)
        return;
    }
    if (over && engine_take_back(account, temp) == TAKEN) { // the outbox has nothing of it any more, and no order to take it back lies behind it (else it would not be told here):
        Op *op = op_new(OP_UNSEND, account); // that one was lost with the power, and the letter would go after all
        op->temp = temp, taken_note(temp, d->subject), files_first(d, op);
        send_op(op);
        disk_soon();
        return;
    }
    // "Send again", and the power has taken the record with the outbox and the order, and left what was written of the order next: the outbox still has the letter as it was before, in doubt mostly. It is that one,
    // by its number and its version, and not a second one beside it, where "Send again" would send it a third time. Not of answers to an invitation, which have their own way (undone_once): two of them may have one number
    for (int i = 0; i < outbox.n && *d->letter && *d->letter != ANSWER_NAME; i++) {
        Out *is = outbox.v[i];
        if (is->temp >= temp || is->d.account != account || is->d.rev != d->rev || is->filed || is->sent_off || !str_eq(is->d.letter, d->letter)) continue;
        out_unshow(is);
        is->temp = temp, is->ordered = is->old = true, is->failed = is->doubt = is->undone = is->itself = false;
        is->when = when ? when : made, is->d.send_at = d->send_at;
        set_str(&is->error, NULL);
        if (!is->d.sealed && d->sealed) is->d.sealed = xstrdup(d->sealed), is->words_only = false;
        keep(KEEP_OUTBOX);
        keep_now();
        disk_soon();
        touch(CH_OUTBOX);
        return;
    }
    Out *o = xcalloc(1, sizeof *o);
    draft_copy(&o->d, d);
    model_answer_name(&o->d, o->d.sealed);
    o->d.account = account;
    o->d.reply_to_email = o->d.forward_email = o->d.draft_email = 0; // numbers of another run
    for (int i = 0; i < o->d.files.n; i++) o->d.files.v[i].progress = 1;
    o->id = temp_next(); o->temp = temp;
    o->made = made; o->when = when ? when : made;
    Buf to = {0};
    addrs_format(d->to.n ? &d->to : d->cc.n ? &d->cc : &d->bcc, true, &to);
    o->to = to.p ? to.p : xstrdup("");
    o->answers = mail_name_read(account, answers); o->forwards = mail_name_read(account, forwards);
    o->answers_in = o->forwards_in = account;
    o->old = o->ordered = true;
    vec_push(&outbox, o);
    undone_once();
    keep(KEEP_OUTBOX);
    keep_now(); // what is said about it next may be that it failed, and then this is the only place where it is
    disk_soon(); // the run that ordered it may have been killed before that, and here it is read out of the kernel's memory
    touch(CH_OUTBOX);
}
void model_begun(int temp) {
    for (int i = 0; i < outbox.n; i++) if (outbox.v[i]->temp == temp && !outbox.v[i]->begun) outbox.v[i]->begun = true, keep(KEEP_OUTBOX), touch(CH_OUTBOX);
}
void model_partly(int temp, const char *jid) {
    for (int i = 0; i < outbox.n; i++) {
        Out *o = outbox.v[i];
        if (o->temp != temp) continue;
        out_unshow(o);
        o->begun = o->partly = true;
        if (jid) set_str(&o->as, jid);
        out_show(o);
        keep(KEEP_OUTBOX);
        touch(CH_OUTBOX);
    }
}
static void out_sent(Out *o, Sent how, const char *error, bool lost) { // lost: its order is, and with that all the engine had of it
    if (how == SENT_NO && o->partly && !o->as) how = SENT_YES; // it has gone, and nobody knows which one in Sent it is: then the account says who has not got it
    if (how != SENT_YES) {
        o->failed = true;
        o->arrived = false; // what lay in Sent goes again, or was not this one
        if (o->shown && !o->partly && !(email_get(o->shown) && email_local(m.em[o->shown]))) o->shown = 0; // the server's own, among the scheduled ones: that one is no longer it
        // Refused now, and an earlier try of it may have arrived (finished is the number of that one): that stays as unknown as before, whatever this one says
        const bool before = how == SENT_NO && o->finished;
        o->doubt = how == SENT_DOUBT || o->filed || before;
        if (how == SENT_DOUBT && lost) { if (!o->finished && !o->d.sign && !o->d.encrypt) o->finished = o->temp; } // no finished message is kept under this number: only the one from an earlier time in doubt, if there was any (637)
        else if (how == SENT_DOUBT && o->finished != o->temp && !o->filed) finished_gone(o), o->finished = o->temp;
        if (o->filed) o->filed = o->arrived = false, out_unshow(o), out_show(o); // back in Sent and in doubt, whatever was done with it: nothing of that was carried out
        set_str(&o->error, error && *error ? error : tr("The server did not take the letter."));
        if (before) {
            Buf both = {0};
            buf_fmt(&both, "%s %s", o->error, tr("An earlier try may have arrived. Ask the recipient before you send it again."));
            free(o->error);
            o->error = both.p;
        }
        if (!o->shown && !o->old) out_show(o);
    } else {
        o->sent_off = true;
        finished_gone(o);
        if (error && *error) letter_say(account_of(o->d.account), o->d.subject, error); // sent, but not to everybody
        if (email_get(o->shown) && !email_local(m.em[o->shown])) o->shown = 0; // it has become the server's
        if (own_is_here(o)) out_unshow(o);
        if (email_get(o->shown)) {
            vec_push(&leaving, ((Leaving){o->shown, o->made, now_s() + 30}));
            if (!leave_timer) leave_timer = loop_timer(5, leaving_over, NULL);
            o->shown = 0;
        }
        out_marks(o);
        back_gone(o);
        out_drop(o);
    }
    keep(KEEP_OUTBOX);
    keep_now(); // the engine forgets the news after this: a run that ends now must not leave a letter waiting that has gone
    touch(CH_OUTBOX);
}
void model_sent(int temp, Sent how, const char *error) {
    for (int i = outbox.n; i-- > 0;) if (outbox.v[i]->temp == temp) { out_sent(outbox.v[i], how, error, false); return; }
}
void outbox_flush(void) { // before leaving
    if (outbox.n) keep(KEEP_OUTBOX); // with the time (lies_in_sent)
    for (int i = 0; i < opened.n; i++) if (opened.v[i]->dirty) open_send(opened.v[i]);
}
static void import_free_all(void);
void drafts_reset(void) {
    import_free_all();
    while (opened.n) open_drop(opened.v[0]);
    while (outbox.n) out_drop(outbox.v[0]);
    vec_free(&leaving); vec_free(&known_own); vec_free(&finished_over); vec_free(&over_soon);
    if (over_timer) loop_cancel(over_timer);
    over_timer = 0;
    if (leave_timer) loop_cancel(leave_timer);
    leave_timer = 0;
    vec_free(&opened); vec_free(&outbox);
    for (int i = 0; i < undone.n; i++) { free(undone.v[i].json); free(undone.v[i].mark); }
    vec_free(&undone);
    for (int i = 0; i < uploads.n; i++) uploads.v[i]->d = NULL;
    if (!uploads.n) vec_free(&uploads);
    for (int i = 0; i < unused.n; i++) free(unused.v[i]);
    vec_free(&unused); vec_free(&refused);
    for (int i = 0; i < named.n; i++) free(named.v[i].was), free(named.v[i].is);
    vec_free(&named);
    for (int i = 0; i < troubles.n; i++) free(troubles.v[i].why);
    vec_free(&troubles);
}
void model_put_made(const char *kind, int temp, const char *jid) {
    if (!jid || !*jid) return;
    char *ref = temp_ref(temp);
    if (str_eq(kind, "Draft") || str_eq(kind, "Email")) drafts_made(temp, jid);
    if (str_starts(kind, "Letter")) act_letter_here(temp, jid, str_eq(kind, "LetterThere"));
    if (str_eq(kind, "CalendarEvent") || str_eq(kind, "Calendar")) calendar_made(ref, jid);
    if (str_eq(kind, "ContactCard")) contact_made(ref, jid);
    for (int a = 0; str_eq(kind, "Identity") && a < m.accounts.n; a++)
        for (int i = 0; i < m.accounts.v[a]->identities.n; i++)
            if (str_eq(m.accounts.v[a]->identities.v[i].id, ref)) set_str(&m.accounts.v[a]->identities.v[i].id, jid);
    free(ref);
}
static void out_json(JW *w, const Out *o, bool taken) {
    jw_obj(w);
    if (taken || o->undone) jw_kbool(w, "undone", true);
    if (o->itself) jw_kbool(w, "itself", true); // and the program did that: see by_itself
    jw_kint(w, "id", o->id); jw_kint(w, "temp", o->temp); jw_kint(w, "when", o->when); jw_kint(w, "made", o->made); jw_kstr(w, "toText", o->to);
    if (o->error) jw_kstr(w, "error", o->error);
    if (o->doubt) jw_kbool(w, "doubt", true);
    if (o->filed) jw_kbool(w, "filed", true);
    if (o->begun) jw_kbool(w, "begun", true);
    if (o->partly) jw_kbool(w, "partly", true);
    if (o->as) jw_kstr(w, "as", o->as);
    if (o->finished) jw_kint(w, "finished", o->finished);
    if (o->own) jw_kstr(w, "own", o->own);
    jw_kint(w, "draft", o->d.id);
    link_json(w, "answers", "answersIn", o->d.reply_to_email, o->answers, o->answers_in);
    link_json(w, "forwards", "forwardsIn", o->d.forward_email, o->forwards, o->forwards_in);
    draft_put(w, &o->d, false);
    if (o->d.sealed && !o->d.sign && !o->d.encrypt) jw_kstr(w, "message", o->d.sealed);
    if (o->words_only) jw_kbool(w, "wordsOnly", true);
    const i64 until = o->ordered ? clock_now() : o->until;
    if (until) jw_kint(w, "until", until);
    jw_end_obj(w);
}
void outbox_save(JW *w) {
    jw_kint(w, "next", temp_last);
    jw_key(w, "outbox");
    jw_arr(w);
    for (int i = 0; i < outbox.n; i++) if (outbox.v[i] != undone_now) out_json(w, outbox.v[i], false);
    for (int i = 0; i < undone.n; i++) jw_raw(w, undone.v[i].json);
    jw_end_arr(w);
}
static char *dup_key(const Json *j, const char *k) { return dup(json_str(j, k)); }
// An answer to an invitation as calmodel.c makes it, for the entries of earlier versions: they do not say that there was a finished message. A plain letter
// that somebody called so himself is taken for one, too: then it can be taken back, and not be tried again as it is
static bool like_answer(const Draft *d) {
    static const char *const STATUS[] = {"Accepted: ", "Declined: ", "Tentative: "};
    bool is = false;
    for (int i = 0; i < COUNT(STATUS); i++) is |= d->subject && str_starts(d->subject, STATUS[i]);
    return is && d->plain && !d->html && d->to.n == 1 && !d->cc.n && !d->bcc.n && !d->files.n && !d->sign && !d->encrypt;
}
void model_answer_name(Draft *d, const char *message) { if (message && *d->letter != ANSWER_NAME && like_answer(d) && event_answer_name(message, d->letter)) d->rev = 0; }
// It is to be encrypted, and of the time before Encrypt was on a version was saved in the open. The order to take that one away went long before this letter into the outbox; but the power can take one frame of
// the log and leave those after it, and then the open one goes up, or stays there, and nobody knows of it. Which one was saved last stands with the letter until it is taken away (saved_key), so it is ordered again. Not
// one that was saved later: that is the letter as it goes on (out_older). Nor where a file of this one is not here: it may be only in there
static void open_left(void *user) {
    (void)user;
    for (int i = 0; i < outbox.n && !m.demo; i++) {
        Out *o = outbox.v[i];
        const Draft *d = &o->d;
        if (o->looked || !o->old || !d->encrypt || !account_of(d->account)) continue;
        o->looked = true;
        const int rev = draft_saved_rev(d->letter);
        char *mark = rev && rev < d->rev ? draft_saved_mark(d->letter) : NULL;
        bool goes = mark && !str_eq(mark, d->mark) && !draft_was_sealed(mark);
        for (int k = 0; k < d->files.n && goes; k++) {
            const OutFile *f = &d->files.v[k];
            goes = !f->size || f->data.n || mail_kept_there(f->kept) || mail_kept_there(f->blob) || engine_back_has(d->letter, d->rev, k); // where it was taken from another one may lie by now
        }
        if (goes) {
            char key[40];
            take_back(d->account, 0, 0, mark, true, NULL);
            saved_key(d->letter, key), engine_save_blob(key, NULL);
        }
        free(mark);
    }
}
void outbox_load(const Json *j) {
    // Beyond the last one kept, and beyond all that the engine has found on the disk (model_temp_used): a run that was killed
    // gave out more of them than it could write here. None may name a second thing
    enum { GAP = 50000 };
    // And not always as far beyond: when the power went before a run's own number was on the disk, the next run reads the same one, and would give the names of that run's drafts to other letters (622)
    u32 far;
    random_bytes(&far, sizeof far);
    temp_last = MAX(temp_last, (int)CLAMP(json_int(j, "next", 0) + GAP + far % GAP, 0, 0x7FFFFFF0));
    for (const Json *b = json_get(j, "outbox") ? json_get(j, "outbox")->child : NULL; b; b = b->next) model_temp_used((int)json_int(b, "id", 0)), model_temp_used((int)json_int(b, "temp", 0));
    for (const Json *b = json_get(j, "outbox") ? json_get(j, "outbox")->child : NULL; b; b = b->next) {
        Out *o = xcalloc(1, sizeof *o);
        if (out_find((int)json_int(b, "id", 0))) { free(o); continue; }
        o->id = (int)json_int(b, "id", 0); o->temp = (int)json_int(b, "temp", 0); o->when = json_int(b, "when", 0); o->made = json_int(b, "made", o->when);
        o->to = xstrdup(json_str(b, "toText"));
        o->error = dup_key(b, "error");
        o->undone = json_bool(b, "undone", false), o->itself = json_bool(b, "itself", false);
        if (o->undone && !o->error) set_str(&o->error, o->itself ? tr("Fosta closed before this letter was ready to go, and it was not sent. Take it back, and send it again.") // he has pressed nothing
                                                                 : tr("You took this letter back, and Fosta closed right after that. It was not sent."));
        o->failed = o->error != NULL;
        o->doubt = json_bool(b, "doubt", false);
        o->filed = json_bool(b, "filed", false);
        o->begun = json_bool(b, "begun", false);
        o->partly = json_bool(b, "partly", false);
        o->as = dup_key(b, "as");
        o->finished = (int)json_int(b, "finished", 0);
        o->own = dup_key(b, "own");
        Draft *d = &o->d;
        draft_take(b, d);
        d->id = (int)json_int(b, "draft", 0);
        if (!d->sign && !d->encrypt) d->sealed = dup_key(b, "message");
        o->until = json_int(b, "until", 0);
        o->words_only = !d->sealed && (json_bool(b, "wordsOnly", false) || (!o->until && like_answer(d)));
        for (int i = 0; i < d->files.n; i++) d->files.v[i].progress = 1;
        o->answers_in = (int)json_int(b, "answersIn", d->account); o->forwards_in = (int)json_int(b, "forwardsIn", d->account); // their emails are not loaded yet
        o->answers = mail_name_read(o->answers_in, json_str(b, "answers")); o->forwards = mail_name_read(o->forwards_in, json_str(b, "forwards"));
        o->old = true;
        model_answer_name(d, d->sealed);
        posted_mend(o), out_older(o);
        vec_push(&outbox, o);
    }
    undone_once();
    if (outbox.n && !m.demo) disk_soon(), loop_timer(0, open_left, NULL); // likewise
}
// The server's copy of it, by its Message-ID and by nothing else: an answer from a moment before, to the same person and with the same subject, is another letter, and this one would be lost without a word.
// An earlier version of the program wrote none down: then nobody knows, and the person is asked
static bool lies_in_sent(const Out *o) {
    if (o->begun || (o->d.encrypt && o->d.bcc.n)) return false; // that is the letter for To and Cc: whether those in Bcc have theirs it does not say
    const size_t n = o->own ? strlen(o->own) : 0;
    for (int i = m.n_em - 1; n && i > 0; i--) {
        const Email *e = email_get(i);
        const char *id = e && e->message_id ? e->message_id + (*e->message_id == '<') : "";
        if (strncmp(id, o->own, n) || (strchr(o->own, '@') ? id[n] && id[n] != '>' : id[n] != '@')) continue;
        if (e->account == o->d.account && !email_local(e) && !(e->flags & F_DRAFT) && email_in_role(e, ROLE_SENT)) return true;
    }
    return false;
}
// Letters of an earlier run that wait, and the engine has neither an order for them nor news. Those that lie in Sent went out while that run was ending.
// Of all others the order was lost, as by a power cut (578, 582): nobody says that such a letter has gone, it stays and the person is asked
void outbox_check(void) {
    open_left(NULL);
    for (int i = 0; i < outbox.n && !m.demo; i++) { // of an earlier run, as soon as its account and what it answers are here
        Out *o = outbox.v[i];
        if (o->partly) { out_show(o); continue; }
        const Account *a = account_of(o->d.account);
        if (!o->shown && (box_role(o->d.account, ROLE_SENT) || (a && a->sync >= 1))) out_show(o); // a new account may have no Sent on the server yet: it gets one, or a letter that failed is nowhere (594)
        else if (o->shown && !o->linked && (!o->filed || email_live(o->shown)) && email_find(o->answers_in, o->answers)) { out_unshow(o); out_show(o); }
    }
    if (m.demo || engine_pending()) return;
    for (int i = outbox.n; i-- > 0;) {
        Out *o = outbox.v[i];
        Account *a = account_of(o->d.account);
        if (o->partly && o->failed && o->there && !model_find(o->d.account, o->as) && a && a->state == ACC_OK && a->sync >= 1) { out_forget(o); continue; } // the person has deleted the letter from Sent: that is an answer, too
        if (o->filed && o->old && a && a->state == ACC_OK && a->sync >= 1) { o->old = false; out_push(o); continue; } // the order was lost; done twice it does no harm
        if (o->old && !o->failed && !o->filed && a && a->state == ACC_OK && a->sync >= 1 && o->when + 45 < clock_now() && !engine_on_the_way(o->d.account, o->temp)) // else the server has one for later, and is still at it: called doubtful it might be sent once more (910)
            lies_in_sent(o) ? out_sent(o, SENT_YES, NULL, true)
                            : out_sent(o, SENT_DOUBT, tr("Fosta closed while this letter was waiting, and cannot tell whether it arrived. Ask the recipient before you send it again."), true);
    }
}

// ── Answers ─────────────────────────────────────────────────────
static void escape(Buf *out, const char *s, bool breaks) {
    for (; s && *s; s++) {
        if (*s == '<') buf_str(out, "&lt;");
        else if (*s == '>') buf_str(out, "&gt;");
        else if (*s == '&') buf_str(out, "&amp;");
        else if (*s == '"') buf_str(out, "&quot;");
        else if (*s == '\n' && breaks) buf_str(out, "<br>\n");
        else if (*s != '\r') buf_ch(out, *s);
    }
}
static bool long_html(const Email *e) { return e->html && strlen(e->html) >= QUOTE_LONG; }
static void letter_html(const Email *e, bool later, Buf *out) {
    size_t was = out->n;
    if (later && html_sanitize && long_html(e)) { raw_pack(e->html, out); return; }
    if (e->html && html_sanitize && !html_sanitize(e->html, strlen(e->html), out)) { raw_pack(e->html, out); return; } // the box hangs: nothing is lost, and it is cleaned before it goes to anybody (400)
    if (out->n > was && !(e->text && html_hollow(out->p + was, e->text))) return;
    out->n = was; // a style hides every word of it: then the reader shows the text part, and that is quoted (363)
    // There is only text, or nothing to be seen in the HTML: then the words, never an empty quotation
    if (e->text && e->flowed) { char *lines = mime_unflow(e->text); escape(out, lines, true); free(lines); }
    else if (e->text) escape(out, e->text, true);
    else if (e->html) { Buf t = {0}; html_words(e->html, strlen(e->html), &t); escape(out, t.p, true); buf_free(&t); }
    else escape(out, e->preview, true);
}
bool quote_clean(char **html, const char *text) {
    if (!raw_clean(html)) return false;
    HtmlPart q;
    if (!text || !html_element(*html, strlen(*html), "blockquote", &q)) return true;
    char *in = xstrndup(*html + q.in, q.in_end - q.in);
    if (html_hollow(in, text)) { // as in letter_html
        Buf b = {0};
        buf_add(&b, *html, q.in);
        escape(&b, text, true);
        buf_str(&b, *html + q.in_end);
        free(*html);
        *html = b.p;
    }
    free(in);
    return true;
}
static void letter_text(const Email *e, Buf *out) {
    if (e->text && e->flowed) { char *lines = mime_unflow(e->text); buf_str(out, lines); free(lines); }
    else if (e->text) buf_str(out, e->text);
    else if (e->html) html_words(e->html, strlen(e->html), out);
    else buf_str(out, e->preview);
}
static void when_text(i64 t, char out[64]) {
    static const char *const MONTH[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
    time_t tt = (time_t)t;
    struct tm tm;
    localtime_r(&tt, &tm);
    snprintf(out, 64, "%d %s %d at %02d:%02d", tm.tm_mday, MONTH[CLAMP(tm.tm_mon, 0, 11)], tm.tm_year + 1900, tm.tm_hour, tm.tm_min);
}
static bool addrs_have(const Addrs *a, const char *email) {
    for (int i = 0; i < a->n; i++) if (str_ieq(a->v[i].email, email)) return true;
    return false;
}
// Write as the identity the letter was sent to
static char *identity_for(const Email *e) {
    Account *a = account_of(own_account(e->account));
    if (!a) return NULL;
    const Addrs *l[] = {&e->to, &e->cc, &e->from};
    for (int k = 0; k < 3; k++)
        for (int i = 0; i < a->identities.n; i++) if (addrs_have(l[k], a->identities.v[i].email)) return dup(a->identities.v[i].id);
    return a->identities.n ? dup(a->identities.v[0].id) : NULL;
}
void draft_writes_as(const Email *e, Draft *d) { // the account and the sender of whatever this letter gives rise to: a link in it, an unsubscription (659, 661)
    d->account = own_account(e->account);
    free(d->identity);
    d->identity = identity_for(e);
}
static char *prefixed(const char *prefix, const char *subject) {
    const char *base = subject_base(subject);
    Buf b = {0};
    buf_fmt(&b, "%s%s", prefix, base);
    return str_line(b.p);
}
static void files_along(Draft *out, const Email *e, const char *html) { // html: only the pictures that this HTML shows; NULL: all
    for (int i = 0; i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        if (html) {
            char ref[300];
            snprintf(ref, sizeof ref, "cid:%.290s", f->cid ? f->cid : "");
            if (!f->cid || !*f->cid || !f->blob || !str_istarts(f->type, "image/") || !strstr(html, ref)) continue;
        }
        OutFile n = {.name = dup(f->name), .type = dup(f->type), .cid = dup(f->cid), .blob = dup(f->blob), .size = f->size, .progress = 1, .blob_in = e->account};
        blob_of_now(&n);
        vec_push(&out->files, n);
    }
    draft_marks(out); // of its own: what another letter says of its files, whoever wrote it, means nothing here
}
// Whom an answer goes to. The words on every button that begins one are made of this and of nothing else (651)
void draft_answers(int id, bool all, Addrs *to, Addrs *cc) {
    const Email *e = email_get(id);
    if (!e) return;
    const int account = own_account(e->account);
    bool mine = account == e->account ? m.hot[id].bits & H_MINE : e->from.n && me_in_account(account, e->from.v[0].email); // what the owner of the mailbox wrote is not ours
    // A form on one's own web site writes in one's name, and the customer stands in Reply-To. What lies in Sent was written by oneself, whoever was to get the answers (658)
    for (int i = 0; mine && i < e->reply_to.n && !email_in_role(e, ROLE_SENT); i++) mine = me_in_account(account, e->reply_to.v[i].email);
    const Addrs *first = mine ? &e->to : e->reply_to.n ? &e->reply_to : &e->from;
    for (int i = 0; i < first->n; i++) if (!addrs_have(to, first->v[i].email)) addr_push(to, first->v[i].name, first->v[i].email);
    const Addrs *more[] = {&e->to, &e->cc};
    for (int k = mine ? 1 : 0; all && k < 2; k++)
        for (int i = 0; i < more[k]->n; i++) {
            const Addr *a = &more[k]->v[i];
            if (!me_in_account(account, a->email) && !addrs_have(to, a->email) && !addrs_have(cc, a->email)) addr_push(cc, a->name, a->email);
        }
}
static void reply(int id, bool all, const char *quote_html, bool later, Draft *out) {
    *out = (Draft){.id = temp_next()};
    Email *e = email_get(id);
    if (!e) return;
    out->account = own_account(e->account);
    out->reply_to_email = id;
    out->identity = identity_for(e);
    out->plain = !e->html && e->text;
    out->subject = prefixed("Re: ", e->subject);
    draft_answers(id, all, &out->to, &out->cc);
    char when[64];
    when_text(e->sent ? e->sent : e->date, when);
    char *who = str_line(xstrdup(e->from.n ? person_name(e->from.v[0].email, e->from.v[0].name) : "somebody")); // one line, wherever the name comes from: what stands above the quotation is the person's own
    Buf h = {0}, t = {0}, body = {0};
    buf_fmt(&h, "<div class=\"fosta-quote\"><p>On %s, ", when);
    escape(&h, who, false);
    buf_str(&h, " wrote:</p><blockquote>");
    if (quote_html) buf_str(&h, quote_html); else letter_html(e, later, &h);
    buf_str(&h, "</blockquote></div>");
    out->html = h.p;
    if (!out->plain && e->html) files_along(out, e, quote_html ? quote_html : e->html); // or the quotation shows empty frames to everybody (758)
    if (later && !quote_html && long_html(e)) { free(who); return; } // its words as text: who opens it here reads them out of the HTML
    buf_fmt(&t, "On %s, %s wrote:\n> ", when, who);
    if (quote_html) html_words(quote_html, strlen(quote_html), &body); else letter_text(e, &body);
    while (body.n && (u8)body.p[body.n - 1] <= ' ') body.p[--body.n] = 0;
    for (const char *s = body.p; s && *s; s++) {
        if (*s != '\r') buf_ch(&t, *s);
        if (*s == '\n') buf_str(&t, s[1] == '>' ? ">" : "> ");
    }
    buf_ch(&t, '\n');
    out->text = t.p;
    buf_free(&body);
    free(who);
}
void draft_reply(int id, bool all, const char *quote_html, Draft *out) { reply(id, all, quote_html, true, out); }
void draft_reply_whole(int id, Draft *out) { reply(id, false, NULL, false, out); }
void draft_forward(int id, bool as_attachment, Draft *out) {
    *out = (Draft){.id = temp_next()};
    Email *e = email_get(id);
    if (!e) return;
    out->account = own_account(e->account); // its files lie in the other one: the composer brings them along, by blob_in
    out->forward_email = id;
    as_attachment |= e->cut; // the whole of it, not the beginning that is here
    out->as_attachment = as_attachment;
    out->identity = identity_for(e);
    out->subject = prefixed("Fwd: ", e->subject);
    if (as_attachment) return; // the engine attaches the letter itself
    out->plain = !e->html && e->text;
    char when[64];
    when_text(e->sent ? e->sent : e->date, when);
    Buf from = {0}, to = {0}, h = {0}, t = {0};
    addrs_format(&e->from, false, &from);
    addrs_format(&e->to, false, &to);
    char *subject = str_line(xstrdup(e->subject));
    const char *row[][2] = {{"From", str_line(from.p)}, {"Date", when}, {"Subject", subject}, {"To", str_line(to.p)}};
    buf_str(&h, "<div class=\"fosta-quote\"><p>Forwarded message</p><p>");
    buf_str(&t, "Forwarded message\n");
    for (int i = 0; i < COUNT(row); i++) {
        buf_fmt(&h, "%s<b>%s:</b> ", i ? "<br>" : "", row[i][0]);
        escape(&h, row[i][1], false);
        buf_fmt(&t, "%s: %s\n", row[i][0], row[i][1] ? row[i][1] : "");
    }
    buf_str(&h, "</p><blockquote>");
    letter_html(e, true, &h);
    buf_str(&h, "</blockquote></div>");
    out->html = h.p;
    if (long_html(e)) buf_free(&t); // as in reply
    else {
        buf_ch(&t, '\n');
        letter_text(e, &t);
        out->text = t.p;
    }
    buf_free(&from); buf_free(&to); free(subject);
    files_along(out, e, NULL);
}
static char *percent(const char *s, size_t n) {
    Buf b = {0};
    buf_str(&b, "");
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n && hex_value(s[i + 1]) >= 0 && hex_value(s[i + 2]) >= 0) {
            char c = (char)(hex_value(s[i + 1]) << 4 | hex_value(s[i + 2]));
            if (c) buf_ch(&b, c);
            i += 2;
        } else buf_ch(&b, s[i]);
    }
    return b.p;
}
void draft_mailto(const char *url, Draft *out) {
    *out = (Draft){.id = temp_next(), .account = m.accounts.n ? m.accounts.v[0]->id : 0};
    Identity *who = identity_of(out->account, NULL);
    if (who) out->identity = dup(who->id);
    if (!url) return;
    if (str_istarts(url, "mailto:")) url += 7;
    size_t n = strcspn(url, "?#");
    char *to = percent(url, n);
    addrs_parse(to, &out->to);
    free(to);
    // Only what a web page may decide: never attachments, never a sender
    for (const char *s = url[n] == '?' ? url + n + 1 : NULL; s && *s;) {
        size_t len = strcspn(s, "&");
        const char *eq = memchr(s, '=', len);
        if (eq) {
            char *v = percent(eq + 1, len - (size_t)(eq + 1 - s));
            size_t k = (size_t)(eq - s);
            if (k == 2 && !strncasecmp(s, "to", 2)) addrs_parse(v, &out->to);
            else if (k == 2 && !strncasecmp(s, "cc", 2)) addrs_parse(v, &out->cc);
            else if (k == 3 && !strncasecmp(s, "bcc", 3)) addrs_parse(v, &out->bcc);
            else if (k == 7 && !strncasecmp(s, "subject", 7)) set_str(&out->subject, str_line(v));
            else if (k == 4 && !strncasecmp(s, "body", 4)) {
                Buf h = {0};
                set_str(&out->text, v);
                buf_str(&h, "<p>");
                escape(&h, v, true);
                buf_str(&h, "</p>");
                free(out->html);
                out->html = h.p;
            }
            free(v);
        }
        s += len;
        if (*s) s++;
    }
}

// ── Receipts ────────────────────────────────────────────────────
// A finished message, sent like any other; servers need no extension for it
void receipt_send(const Email *e) {
    Identity *who = NULL;
    char *id = identity_for(e), *want = e->headers ? mime_header(e->headers, "Disposition-Notification-To", true) : NULL;
    who = identity_of(e->account, id);
    free(id);
    Draft d = {.account = e->account, .identity = who ? dup(who->id) : NULL};
    addrs_parse(want, &d.to);
    free(want);
    if (!d.to.n && e->from.n) addr_push(&d.to, e->from.v[0].name, e->from.v[0].email);
    if (!who || !d.to.n || !addr_valid(d.to.v[0].email)) { draft_free(&d); return; }
    while (d.to.n > 1) { free(d.to.v[d.to.n - 1].name); free(d.to.v[--d.to.n].email); } // one is enough, whatever they ask
    char when[64], subject[400], mark[24];
    u8 r[8];
    time_t now = (time_t)clock_now();
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(when, sizeof when, "%a, %d %b %Y %H:%M:%S +0000", &tm);
    random_bytes(r, sizeof r);
    snprintf(mark, sizeof mark, "%02x%02x%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);
    // Encoded words for the subject; the original's own line breaks never get in
    snprintf(subject, sizeof subject, "%.300s", e->subject);
    str_line(subject);
    int n = (int)strlen(subject);
    while (n && ((u8)subject[n - 1] & 0xC0) == 0x80) subject[--n] = 0;
    if (n && (u8)subject[n - 1] >= 0xC0) subject[--n] = 0;
    d.subject = xstrdup("");
    Buf s = {0}, b = {0};
    buf_fmt(&s, "Read: %s", e->subject);
    set_str(&d.subject, s.p);
    buf_free(&s);
    const char *host = strrchr(who->email, '@');
    buf_fmt(&b, "Date: %s\r\nFrom: <%s>\r\nTo: <%s>\r\nMessage-ID: <%s.receipt@%s>\r\nSubject: ", when, who->email, d.to.v[0].email, mark, host ? host + 1 : "localhost");
    static const char HEX[] = "0123456789ABCDEF";
    const char *p = subject;
    buf_str(&b, "Read:");
    while (*p) { // whole characters, at most 75 octets to a word
        size_t at = 0;
        buf_str(&b, "\r\n =?utf-8?Q?");
        while (*p && at < 48) {
            int len = utf8_after(p, (int)strlen(p), 0);
            for (int i = 0; i < len; i++, p++, at += 3) { buf_ch(&b, '='); buf_ch(&b, HEX[(u8)*p >> 4]); buf_ch(&b, HEX[(u8)*p & 15]); }
        }
        buf_str(&b, "?=");
    }
    if (e->message_id) buf_fmt(&b, "\r\nIn-Reply-To: <%s>\r\nReferences: <%s>", e->message_id, e->message_id);
    buf_fmt(&b, "\r\nAuto-Submitted: auto-replied\r\nMIME-Version: 1.0\r\nContent-Type: multipart/report; report-type=disposition-notification;\r\n boundary=\"%s\"\r\n\r\n"
                "--%s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\nYour letter has been displayed. This does not say that it was read or understood.\r\n\r\n"
                "--%s\r\nContent-Type: message/disposition-notification\r\n\r\nReporting-UA: %s\r\nFinal-Recipient: rfc822;%s\r\n", mark, mark, mark, APP_NAME, who->email);
    if (e->message_id) buf_fmt(&b, "Original-Message-ID: <%s>\r\n", e->message_id);
    buf_fmt(&b, "Disposition: manual-action/MDN-sent-manually; displayed\r\n\r\n--%s--\r\n", mark);
    Op *o = op_new(OP_SEND, e->account);
    o->temp = temp_next();
    o->draft = xcalloc(1, sizeof *o->draft);
    d.id = temp_next();
    *o->draft = d;
    o->json = b.p;
    send_op(o); // no entry in the outbox: it is not a letter of one's own
}

// ── From and to files ───────────────────────────────────────────
void file_unread(const char *path, char err[256]) {
    struct stat st; // looked at again: map_file gives nothing for an empty file and for a folder, and errno is an older one then
    int why = stat(path, &st) ? errno : 0;
    FILE *f = !why && S_ISREG(st.st_mode) ? fopen(path, "rbe") : NULL; // not a pipe: that would wait for somebody to write
    if (!why && S_ISREG(st.st_mode) && !f) why = errno;
    if (f) fclose(f);
    const char *say = why == ENOENT || why == ENOTDIR ? tr("This file is no longer there.") : why == EACCES || why == EPERM ? tr("You are not allowed to read this file.")
        : !why && S_ISREG(st.st_mode) && !st.st_size ? tr("This file is empty.") : tr("This file cannot be read.");
    snprintf(err, 256, "%s", say);
}
void file_unwritten(char err[256]) {
    const char *say = errno == ENOSPC || errno == EDQUOT ? tr("The disk is full. The file was not written.")
        : errno == EACCES || errno == EPERM || errno == EROFS ? tr("You are not allowed to write there. Choose another folder.")
        : errno == ENOENT || errno == ENOTDIR ? tr("This folder is no longer there. Choose another one.") : tr("The file could not be written.");
    snprintf(err, 256, "%s", say);
}
// A file of many letters is taken in slices, so that the window goes on living meanwhile, and read on only while few of them wait (749).
// lax, tight, bare: how its writer has gone about it, see mbox_habits
// An import may wait for hours, and the file is somebody else's: it may be cut short meanwhile, or lie on a stick that is pulled out, and then whoever reads on dies of a SIGBUS.
// So import_have asks first; safe: up to there it is known to be readable in this turn. bad: it is not. most: a larger letter the server would not take. over: such a one is being skipped (842, 843)
typedef struct { Map f; const char *at, *end; int box, deed; bool mbox, lax, tight, bare[2], posted, look; Dict ids, here; int fd; const char *safe; bool bad, over; ptrdiff_t most; } Import; // ids: the letters here by their Message-ID; here: those of the mailbox by email_key; look: more may lie there than we know of
static Vec(Import *) imports;
typedef struct { int account, n; size_t bytes; } Importing;
static Vec(Importing) importing; // letters that are on their way there
enum { IMPORT_WAIT = 50, IMPORT_WAIT_BYTES = 8 << 20 };
static int import_rest(const Import *x);
int account_waiting(int id) {
    int n = m.demo ? 0 : engine_account_pending(id);
    for (int i = 0; i < m.accounts.n; i++) {
        const Account *a = m.accounts.v[i];
        if (a->id != id && a->parent != id) continue;
        n += act_held(a->id);
        for (int k = 0; k < importing.n; k++) if (importing.v[k].account == a->id) n += importing.v[k].n;
        for (int k = 0; k < imports.n; k++) if ((box_get(imports.v[k]->box) ? box_get(imports.v[k]->box)->account : 0) == a->id) n += import_rest(imports.v[k]); // of a large file
    }
    return n;
}
int imports_busy(void) {
    int n = imports.n;
    for (int i = 0; i < importing.n; i++) n += importing.v[i].n;
    return n;
}
static void importing_more(int account, size_t bytes) {
    int i = 0;
    while (i < importing.n && importing.v[i].account != account) i++;
    if (i == importing.n) vec_push(&importing, ((Importing){account, 0, 0}));
    importing.v[i].n++, importing.v[i].bytes += bytes;
}
static bool importing_full(int account) {
    for (int i = 0; i < importing.n; i++) if (importing.v[i].account == account) return importing.v[i].n >= IMPORT_WAIT || importing.v[i].bytes >= IMPORT_WAIT_BYTES;
    return false;
}
static void import_more(void *user);
static void importing_less(int account, size_t bytes) {
    for (int i = 0; i < importing.n; i++) if (importing.v[i].account == account) { importing.v[i].n--, importing.v[i].bytes -= bytes; break; }
    if (!imports_busy()) keep(KEEP_IMPORTS);
    for (int i = 0; i < imports.n && !importing_full(account); i++) if (!imports.v[i]->posted) imports.v[i]->posted = true, loop_post(import_more, imports.v[i]); // it waited for this
}
// Of an import that is not through only this is written down, when it begins and when it has ended: so the next start can say that some of it may be missing (706)
void imports_save(JW *w) {
    const Mailbox *b = imports.n ? box_get(imports.v[0]->box) : NULL; // the rest of a large file
    int account = b ? b->account : 0;
    for (int i = 0; i < importing.n; i++) if (importing.v[i].n) account = importing.v[i].account;
    if (account) jw_kint(w, "account", account);
}
void imports_load(const Json *j) { if (!imports_busy()) account_say(account_of((int)json_int(j, "account", 0)), tr("Fosta closed before an import was finished. Some of its letters may be missing: look, and import the file once more.")); } // busy: the keyring opened late, and it is the note of this run

// What an import brought, so that it can be taken back: exactly these letters go to the trash. The id of a letter is not for
// ever: Stalwart gives a new one to those of a conversation that is joined with another, and a file full of letters does just
// that. Its Message-ID and its size tell who it is then, but only where the new id comes in the very moment in which the old one
// goes: the same letter may come from somewhere else at any other time. When in doubt an imported letter stays in the inbox, and
// no other one goes to the trash: one without a Message-ID is known by its id alone, and one that the server did not take is not looked for
typedef enum { ON_ITS_WAY, HERE, FAILED, CALLED_OFF } Came;
typedef struct { Came came; int deed, account, box, next; bool known_as, seen, gone; u64 key, sum; size_t size; char *jid; double told; } Brought; // sum: of its bytes. next: another one with this key, 0: none. known_as: it has a Message-ID. seen: the letter with this id was here, gone: and is not there any more. told: when the server gave the id
static Vec(Brought) brought;
static int brought_base;       // those of an earlier run of the model: their answers may still come
// all: letters in the file, -1: too many to count beforehand. said: how many its name tells of, -1: none. Of those read: up went to the server, or came at once, and waiting are the ones it has not
// answered; came: are there. rest: not all of the file was read. known: were there already. on_way: come with another file. twice: in the file. dropped: deleted in Thunderbird, which keeps them in the file for a while. why: of the first that was refused
typedef struct { bool done, off, cut, reading, told, rest; int box, account, all, said, read, up, waiting, came, known, on_way, twice, dropped, refused; char *where, *why; } ImportDeed;
static Vec(ImportDeed) deeds;       // each mail_import is one, its number is the place here and 1; done: once; off: taken back; cut: some of it never went up
static int letters_brought;
static Dict brought_by;        // key: the place in brought and 1
typedef struct { int email; double at; } Arrived;
static struct { int timer; Vec(Arrived) v; } arrived; // letters that say they are one of these, under an id that we do not know
enum { AT_ONCE = 6, SOON = 120 }; // seconds. The old id is told right after the new one; and an id that never showed itself is given up after some minutes
static u64 letter_key(int account, const char *mid, size_t n, u64 size) { return hash_bytes(&(u64[]){(u64)account, size}, 16, hash_bytes(mid ? mid : "", mid ? n : 0, 5)) | 1; }
static u64 email_key(const Email *e) { return letter_key(e->account, e->message_id, e->message_id ? strlen(e->message_id) : 0, (u64)e->size); }
static u64 source_key(int account, const char *p, size_t n, const char **name, size_t *len_) { // name: its Message-ID, len_ 0: none
    const char *end = p + n, *mid = NULL;
    size_t len = 0;
    for (const char *s = p; s && s < end && *s != '\n' && *s != '\r'; s = memchr(s, '\n', (size_t)(end - s)), s = s ? s + 1 : NULL) {
        if (end - s < 12 || strncasecmp(s, "Message-ID:", 11)) continue;
        for (s += 11; s < end && strchr(" \t\r\n", *s) && *s; s++);
        if (s >= end || *s != '<') break;
        mid = s + 1;
        while (mid + len < end && !strchr("> \t\r\n", mid[len])) len++;
        break;
    }
    *name = mid, *len_ = len;
    return letter_key(account, len ? mid : NULL, len, n);
}
static u64 letter_sum(const char *p, size_t n) { return hash_bytes(p, n, 734); }
static int brought_new(const Mailbox *b, int deed, const char *p, size_t n, const char *jid) {
    Brought x = {.came = jid ? HERE : ON_ITS_WAY, .deed = deed, .account = b->account, .box = b->id, .jid = jid ? xstrdup(jid) : NULL, .seen = jid, .sum = letter_sum(p, n), .size = n};
    const char *mid;
    size_t len;
    x.key = source_key(b->account, p, n, &mid, &len);
    x.known_as = len > 0;
    x.next = dict_get(&brought_by, x.key);
    vec_push(&brought, x);
    dict_set(&brought_by, x.key, brought.n);
    return brought.n;
}
static const Mailbox *trash_of(int account) { // NULL: an owner who keeps his to himself
    const Account *a = account_of(account);
    const Mailbox *b = box_role(account, ROLE_TRASH);
    return a && a->parent ? b && *b->jid != '#' ? b : NULL : box_get(b ? b->id : box_for_role(account, ROLE_TRASH));
}
static Brought *brought_as(const Email *e) { // the one that goes by the id of this letter
    for (int i = dict_get(&brought_by, email_key(e)); i; i = brought.v[i - 1].next) if (str_eq(brought.v[i - 1].jid, e->jid) && brought.v[i - 1].account == e->account) return &brought.v[i - 1];
    return NULL;
}
static void letter_there(Brought *x, bool off, const Mailbox *trash) { // it goes to the trash, or back. One that is on its way comes here again with its answer
    if (x->came != HERE || x->gone) return;
    Email *e = email_get(email_find(x->account, x->jid));
    if (!e) { boxes_send(x->account, x->jid, off ? trash->id : x->box, off ? x->box : trash->id); return; }
    if (off && !email_in(e, x->box)) return; // somebody has put it elsewhere
    EState s = state_of(e);
    state_box(&s, off ? x->box : trash->id, false);
    if (!off || !s.boxes.n) state_box(&s, off ? trash->id : x->box, true);
    email_put(e, &s);
    state_free(&s);
}
static void new_id(Brought *x, const Email *e) {
    set_str(&x->jid, e->jid);
    x->seen = true, x->gone = false;
    const Mailbox *trash = deeds.v[x->deed - 1].off ? trash_of(x->account) : NULL;
    if (trash) letter_there(x, true, trash);
}
static int stopping;
static bool unwanted(void *user) { // it has not gone up yet
    int i = (int)(intptr_t)user - brought_base;
    if (i < 1 || i > brought.n || brought.v[i - 1].deed != stopping || brought.v[i - 1].came != ON_ITS_WAY) return false;
    brought.v[i - 1].came = CALLED_OFF;
    deeds.v[stopping - 1].cut = true, deeds.v[stopping - 1].waiting--;
    importing_less(brought.v[i - 1].account, brought.v[i - 1].size);
    return true;
}
static void import_free(Import *x);
static void *kimport_get(int id) { static char here; return id > 0 && id <= deeds.n && deeds.v[id - 1].done && !deeds.v[id - 1].off ? &here : NULL; }
static void *kimport_copy(const void *p) { (void)p; return xstrdup(""); }
static void kimport_put(int id, const void *from, const void *to) {
    (void)from;
    if (id < 1 || id > deeds.n) return;
    if (!deeds.v[id - 1].done) { deeds.v[id - 1].done = true; return; } // the import itself does it
    const bool off = !to;
    if (deeds.v[id - 1].off == off) return;
    deeds.v[id - 1].off = off;
    for (int i = imports.n; off && i-- > 0;) if (imports.v[i]->deed == id) import_free(imports.v[i]), deeds.v[id - 1].cut = true; // the rest of a large file
    stopping = id;
    if (off && !m.demo) engine_imports_stop(unwanted);
    const Mailbox *trash = NULL;
    for (int i = 0; i < brought.n; i++) {
        Brought *x = &brought.v[i];
        if (x->deed != id) continue;
        if (!trash) trash = trash_of(x->account);
        if (!trash) return;
        letter_there(x, off, trash);
    }
}
const KindInfo kind_import = {kimport_get, kimport_copy, free, kimport_put};
bool import_counted(int id) { return id > 0 && id <= deeds.n && deeds.v[id - 1].said >= 0; }
bool import_cut(int id) { return id > 0 && id <= deeds.n && deeds.v[id - 1].cut; }
bool import_stuck(int id, MayNot *why) {
    for (int i = 0; i < brought.n; i++) {
        const Brought *x = &brought.v[i];
        if (x->deed != id) continue;
        const Account *a = account_of(x->account);
        const Mailbox *b = box_get(x->box), *trash = a && a->parent ? trash_of(x->account) : NULL;
        if (!a || !a->parent || !b || (trash && trash->may_add && b->may_remove)) return false;
        if (why) *why = !b->may_remove ? (MayNot){1, MAY_NOT_LEAVE, b->id, a->id, ROLE_NONE} : trash ? (MayNot){1, MAY_NOT_ENTER, trash->id, a->id, ROLE_NONE} : (MayNot){1, MAY_NOWHERE, 0, a->id, ROLE_TRASH};
        return true;
    }
    return false;
}
// The id that the server gave us never showed itself, and the same letter has come under another one: it was joined at once
static void arrived_look(void *user) {
    (void)user;
    arrived.timer = 0;
    const double now = now_s();
    int k = 0;
    for (int i = 0; i < arrived.v.n; i++) {
        const Arrived a = arrived.v.v[i];
        const Email *e = email_get(a.email);
        if (!e || now - a.at > SOON || brought_as(e)) continue;
        Brought *found = NULL;
        bool wait = now - a.at < AT_ONCE;
        for (int j = dict_get(&brought_by, email_key(e)); j; j = brought.v[j - 1].next) {
            Brought *x = &brought.v[j - 1];
            if (x->came == ON_ITS_WAY) wait = true;
            if (x->came != HERE || x->seen || a.at > x->told + SOON) continue;
            if (now - MAX(a.at, x->told) < 2) wait = true; else if (!found) found = x;
        }
        if (found) new_id(found, e); else if (wait) arrived.v.v[k++] = a;
    }
    arrived.v.n = k;
    if (k) arrived.timer = loop_timer(1, arrived_look, NULL);
}
void imports_arrived(const Email *e) {
    if (!dict_get(&brought_by, email_key(e))) return;
    Brought *x = brought_as(e);
    if (x) {
        x->seen = true;
        for (int i = 0; i < arrived.v.n; i++) { // the same letter has come under another id a moment ago: one of the two may be the old one (525)
            const Email *n = email_get(arrived.v.v[i].email);
            if (n && n != e && n->account == e->account && email_key(n) == x->key) { engine_unsure(e->account, e->jid); break; }
        }
        return;
    }
    if (!e->message_id || !*e->message_id) return;
    for (int i = m.demo ? 0 : dict_get(&brought_by, email_key(e)); i; i = brought.v[i - 1].next) { // the old one may be one that the server has forgotten to take back
        const Brought *o = &brought.v[i - 1];
        if (o->came == HERE && o->seen && !o->gone && o->account == e->account) engine_unsure(o->account, o->jid), engine_unsure(e->account, e->jid); // or this is the old one, which the server still answers to (525)
    }
    vec_push(&arrived.v, ((Arrived){e->id, now_s()}));
    if (!arrived.timer) arrived.timer = loop_timer(1, arrived_look, NULL);
}
void imports_gone(const Email *e) {
    Brought *x = brought.n ? brought_as(e) : NULL;
    if (!x) return;
    x->gone = true;
    const Email *best = NULL;
    for (int i = 0; x->known_as && i < arrived.v.n; i++) { // it has come a moment ago
        const Email *n = email_get(arrived.v.v[i].email);
        if (!n || n->account != e->account || now_s() - arrived.v.v[i].at > AT_ONCE || email_key(n) != x->key || brought_as(n) || !(email_in(n, x->box) || email_in_role(n, ROLE_TRASH))) continue;
        if (!best || (best->flags != e->flags && n->flags == e->flags)) best = n;
    }
    if (best) new_id(x, best);
}
int mail_imported(void) { return letters_brought; }
static int import_there; // the letter that the last mail_import has found in its place already
int mail_import_there(void) { return import_there; }

// What came of them is said once, when all that go into the same mailbox are over: how many came, and why the others did not (733)
static struct { int timer; Vec(char *) said; } over;
const char *mail_imports_over(void) {
    static char *last;
    free(last);
    last = over.said.n ? over.said.v[0] : NULL;
    if (last) vec_del(&over.said, 0);
    return last;
}
static bool deed_over(const ImportDeed *d) { return !d->reading && !d->waiting; }
static void say_number(Buf *b, int n, const char *one, const char *many) {
    if (!n) return;
    buf_ch(b, ' ');
    if (n == 1) buf_str(b, one); else buf_fmt(b, many, n); // NOLINT: many is one of ours
}
static void deeds_tell(int first) { // and those behind it that go to the same mailbox
    ImportDeed all = {0};
    const ImportDeed *f = &deeds.v[first];
    const int box = f->box;
    for (int i = first; i < deeds.n; i++) if (deeds.v[i].box == box && !deeds.v[i].told && !deed_over(&deeds.v[i])) return;
    for (int i = first; i < deeds.n; i++) {
        ImportDeed *d = &deeds.v[i];
        if (d->box != box || d->told) continue;
        d->told = true;
        const int rest = d->all < 0 ? 0 : MAX(d->all - d->read, 0); // the mailbox has gone in the middle of it, or the file
        if (d->rest && !d->why) d->why = xstrdup(tr("The mailbox is no longer there."));
        if (d->said > d->came) act_imported(i + 1, d->said - d->came), d->said = d->came;
        if (d->off) continue; // taken back: nobody asks any more
        all.came += d->came, all.known += d->known, all.on_way += d->on_way, all.twice += d->twice, all.dropped += d->dropped, all.refused += d->refused + rest, all.rest |= d->rest && d->all < 0;
        if (!all.why) all.why = d->why;
    }
    if (!(all.known + all.on_way + all.twice + all.dropped + all.refused) && !all.rest) return;
    Buf b = {0};
    const int n = all.came + all.known + all.on_way + all.twice + all.refused;
    if (all.rest) buf_fmt(&b, tr("Only %d letters were imported into %s, not all of the file."), all.came, f->where); // how many there are nobody has counted (841)
    else if (all.refused && n == 1) {
        if (all.why) buf_fmt(&b, tr("A letter could not be imported: %s"), all.why); else buf_str(&b, tr("A letter could not be imported. The server refused it."));
    } else if (all.refused) buf_fmt(&b, tr("%d of %d letters were imported into %s."), all.came, n, f->where);
    else if (!all.came) buf_str(&b, tr("There were no new letters."));
    else if (all.came == 1) buf_fmt(&b, tr("Imported 1 letter into %s"), f->where), buf_ch(&b, '.');
    else buf_fmt(&b, tr("Imported %d letters into %s"), all.came, f->where), buf_ch(&b, '.');
    say_number(&b, all.known, tr("1 was there already."), tr("%d were there already."));
    say_number(&b, all.on_way, tr("1 is on its way already."), tr("%d are on their way already."));
    say_number(&b, all.twice, tr("1 was twice in the file."), tr("%d were twice in the file."));
    say_number(&b, all.dropped, tr("1 that was deleted in Thunderbird was left out."), tr("%d that were deleted in Thunderbird were left out."));
    if ((all.refused && n > 1) || all.rest) buf_ch(&b, ' '), buf_str(&b, all.why ? all.why : tr("The server refused the others."));
    if (all.refused || all.rest) account_say(account_of(f->account), b.p), buf_free(&b); else vec_push(&over.said, b.p);
    touch(CH_ACCOUNTS);
}
static void deeds_look(void *user) {
    (void)user;
    over.timer = 0;
    for (int i = 0; i < deeds.n; i++) if (!deeds.v[i].told) deeds_tell(i);
}
static void deed_look(int id) { if (deed_over(&deeds.v[id - 1]) && !deeds.v[id - 1].told && !over.timer) over.timer = loop_timer(.2, deeds_look, NULL); } // the next file may be over in a moment as well
static void imported(const char *jid, const char *err, void *user) {
    int i = (int)(intptr_t)user - brought_base;
    if (i < 1 || i > brought.n) return; // asked before everything began anew
    Brought *x = &brought.v[i - 1];
    ImportDeed *d = &deeds.v[x->deed - 1];
    importing_less(x->account, x->size);
    x->came = !jid ? FAILED : *jid ? HERE : CALLED_OFF; // CALLED_OFF: it was there before, and is not ours to take away
    d->waiting--;
    if (!jid) d->refused++; else if (*jid) d->came++; else d->known++;
    if (!jid && err && *err && !d->why) d->why = xstrdup(err);
    if (jid && *jid) {
        set_str(&x->jid, jid);
        x->told = now_s(), x->seen = email_find(x->account, jid);
        const Mailbox *trash = d->off ? trash_of(x->account) : NULL;
        if (trash) letter_there(x, true, trash);
    }
    deed_look(x->deed);
}
// Is this letter in the mailbox already? Then it does not come in a second time, as when an import that was broken off begins anew (734). Known by its Message-ID and its size; one
// that has no Message-ID by its bytes: only the server has those of a letter that did not come from us, so *look is set and it is asked (jmap_blob.c)
typedef enum { NEW, KNOWN, TWICE, ON_WAY } Known; // the last: from another file, and the server does not have it yet
static bool the_same(const Email *e, const Mailbox *b, const char *mid, size_t len, size_t n) {
    return e && e->size == n && email_in(e, b->id) && (len ? e->message_id && strlen(e->message_id) == len && !memcmp(e->message_id, mid, len) : !e->message_id || !*e->message_id);
}
static bool same_bytes(const Email *e, const char *p, size_t n) { // only where its source is here: in the demo
    Buf b = {0};
    demo_source_write(e, &b);
    const bool same = b.n == n && !memcmp(b.p, p, n);
    buf_free(&b);
    return same;
}
static Known known(const Import *x, const Mailbox *b, const char *p, size_t n, const char *mid, size_t len, u64 key, bool *look) {
    const u64 sum = letter_sum(p, n);
    for (int i = dict_get(&brought_by, key); i; i = brought.v[i - 1].next) {
        const Brought *o = &brought.v[i - 1];
        if (o->box != b->id || deeds.v[o->deed - 1].off || !(o->came == ON_ITS_WAY || (o->came == HERE && !o->gone))) continue;
        if (o->sum != sum && (o->deed == x->deed || !len)) continue; // two in one file have to be the same altogether: their bytes are at hand
        const Email *e = o->came == HERE ? email_get(email_find(o->account, o->jid)) : NULL;
        if (e && !email_in(e, b->id)) continue; // somebody has put it elsewhere
        if (e) import_there = e->id;
        return o->deed == x->deed ? TWICE : o->came == ON_ITS_WAY ? ON_WAY : KNOWN;
    }
    const int in = dict_get(&x->here, key);
    for (int i = x->mbox ? in : 1; i && i < m.n_em; i = x->mbox && !(m.demo && !len) ? m.n_em : i + 1) {
        if (!email_live(i) || !the_same(m.em[i], b, mid, len, n)) continue;
        if (len || (m.demo && same_bytes(m.em[i], p, n))) { import_there = i; return KNOWN; }
        *look = true;
    }
    return NEW;
}
static bool import_one(Import *x, const char *p, size_t n, Mailbox *b, u32 flags, i64 when, bool ours) { // when: what the mbox says about it, 0: nothing. ours: we wrote it, and it is when the letter came
    if (n < 16 || !memchr(p, ':', n)) return false;
    ImportDeed *d = &deeds.v[x->deed - 1];
    const char *mid;
    size_t len;
    bool look = x->look;
    const u64 key = source_key(b->account, p, n, &mid, &len);
    const Known k = known(x, b, p, n, mid, len, key, &look);
    d->read++;
    if (k == KNOWN) d->known++; else if (k == TWICE) d->twice++; else if (k == ON_WAY) d->on_way++;
    if (k != NEW) return true;
    d->up++;
    if (!m.demo) {
        char *name = len ? xstrndup(mid, len) : NULL;
        importing_more(b->account, n), d->waiting++;
        const int at = brought_new(b, x->deed, p, n, NULL);
        engine_import(b->account, p, n, b->jid, &(ImportAs){flags, when, name, look, ours}, imported, (void *)(intptr_t)(brought_base + at));
        free(name);
        return true;
    }
    d->came++;
    Mime *mime = mime_parse(p, n);
    char jid[40];
    snprintf(jid, sizeof jid, "demo-import-%d", temp_next());
    // What it answers may be here already
    char *re = mime->headers ? mime_header(mime->headers, "In-Reply-To", false) : NULL;
    Email *e = email_new(b->account, jid, NULL);
    for (char *save, *id = re ? strtok_r(re, "<> \t\r\n", &save) : NULL; id; id = strtok_r(NULL, "<> \t\r\n", &save)) {
        const Email *to = email_get(dict_get(&x->ids, jid_hash(0, id)));
        if (to && str_eq(to->message_id, id)) { email_thread(e, to->thread); break; }
    }
    free(re);
    mime_to_email(mime, e);
    if (ours && when) e->date = when;
    if (!e->date) e->date = e->sent ? e->sent : when ? when : clock_now();
    e->size = n;
    e->body = BODY_READY;
    if (x->mbox) e->flags &= ~(u32)(F_SEEN | F_STAR | F_ANSWERED); // they are what the file says, not what one line of it says
    e->flags |= flags;
    vec_push(&e->boxes, b->id);
    demo_import(e, mime);
    demo_keep_source(e, p, n);
    model_email_ready(e, false);
    brought_new(b, x->deed, p, n, jid);
    if (e->message_id) dict_set(&x->ids, jid_hash(0, e->message_id), e->id);
    if (x->mbox && !dict_get(&x->here, key)) dict_set(&x->here, key, e->id);
    mime_free(mime);
    return true;
}
static void import_free(Import *x) {
    for (int i = 0; i < imports.n; i++) if (imports.v[i] == x) { vec_del(&imports, i); if (!imports_busy()) keep(KEEP_IMPORTS); break; }
    ImportDeed *d = &deeds.v[x->deed - 1];
    d->reading = false;
    if (x->at >= x->end) d->all = d->read;
    else d->rest = true;
    if (x->bad && !d->why) d->why = xstrdup(tr("This file cannot be read."));
    if (x->fd >= 0) close(x->fd);
    deed_look(x->deed);
    unmap(x->f);
    dict_free(&x->ids), dict_free(&x->here);
    free(x);
}

enum { MOST_UNKNOWN = 100000000 }; // of a letter, while the server has not said it
static bool readable(const Import *x, const char *from, const char *to) {
    static const uintptr_t PAGE = 4095;
    struct stat st;
    if (x->fd >= 0 && (fstat(x->fd, &st) || (u64)st.st_size < (u64)x->f.n)) return false;
    const uintptr_t a = (uintptr_t)from & ~PAGE;
    return to <= from || !madvise((void *)a, (uintptr_t)to - a, MADV_POPULATE_READ) || errno == EINVAL || errno == ENOSYS || errno == EINTR || errno == EAGAIN; // an older kernel does not know it
}
static bool import_have(Import *x, const char *to) { // everything before it, from where this turn began
    enum { AHEAD = 1 << 20 };
    if (to > x->end) to = x->end;
    if (!x->bad && to > x->safe) {
        const char *go = x->end - x->safe > AHEAD && to < x->safe + AHEAD ? x->safe + AHEAD : to;
        if (readable(x, x->safe, go)) x->safe = go; else x->bad = true;
    }
    return !x->bad;
}

// ── mbox ────────────────────────────────────────────────────────
// Four forms that never say which one they are. mboxo writes ">From " for a line "From " and nothing else, mboxrd one ">" more before any number of them, mboxcl
// is one of these two with a Content-Length, mboxcl2 has the length and changes no line; and many programs write whatever they like
static const char *line_next(const char *s, const char *end) { const char *nl = memchr(s, '\n', (size_t)(end - s)); return nl ? nl + 1 : end; }
static bool line_empty(const char *s, const char *next) { return (next - s == 1 && *s == '\n') || (next - s == 2 && *s == '\r' && s[1] == '\n'); }
static bool line_field(const char *s, const char *end) { // "Subject: ..."
    const char *c = s;
    while (c < end && (u8)*c > 32 && (u8)*c < 127 && *c != ':') c++;
    return c > s && c < end && *c == ':';
}
static int one_of(const char *s, const char *names) { // of three letters each; 0: none of them
    for (int i = 0; names[i]; i += 3) if (!strncasecmp(s, names + i, 3)) return i / 3 + 1;
    return 0;
}
static bool mark_time(const char *line, i64 *when) { // "a@x.example Thu Jan  1 00:00:00 2026", also with a zone before or behind the year, without seconds, or "Thu, 1 Jan 2026 00:00:00 +0000"
    for (const char *s = strchr(line, ' '); s; s = strchr(s, ' ')) {
        char mon[4] = "";
        int day = 0, h = 0, mi = 0, sec = 0, year = 0, zone = 0, at = 0;
        while (*s == ' ') s++;
        if (!one_of(s, "SunMonTueWedThuFriSat")) continue;
        const char *d = s + 3 + (s[3] == ',');
        if (*d != ' ') continue;
        if (sscanf(d, " %3[A-Za-z] %2d %2d:%2d%n", mon, &day, &h, &mi, &at) == 4 || sscanf(d, " %2d %3[A-Za-z] %4d %2d:%2d%n", &day, mon, &year, &h, &mi, &at) == 5) d += at; else continue;
        if (*d == ':') { if (sscanf(d, ":%2d%n", &sec, &at) != 1) continue; d += at; }
        for (int i = 0; i < 3 && *d; i++) {
            char word[24] = "";
            at = 0;
            if (sscanf(d, " %23s%n", word, &at) != 1) break;
            d += at;
            const size_t n = strlen(word);
            if ((*word == '+' || *word == '-') && n == 5) zone = atoi(word);
            else if (!year && strspn(word, "0123456789") == n && (n == 4 || n == 2)) year = atoi(word) + (n == 4 ? 0 : atoi(word) < 70 ? 2000 : 1900);
        }
        struct tm tm = {.tm_sec = sec, .tm_min = mi, .tm_hour = h, .tm_mday = day, .tm_mon = one_of(mon, "JanFebMarAprMayJunJulAugSepOctNovDec") - 1, .tm_year = year - 1900};
        if (tm.tm_mon < 0 || day < 1 || day > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 || sec < 0 || sec > 60 || year < 1970) continue;
        *when = timegm(&tm) - (zone / 100 * 3600 + zone % 100 * 60);
        return true;
    }
    return false;
}
// Does a letter begin here? "From here on we are away" does not, whatever stands before it: there has to be a time, and a header behind it (742, 743). In a file whose first
// line has none that we can read (another language) an empty line before it has to do
enum { LINE_MOST = 4000, HEAD_MOST = 1 << 20, WINDOW = 4 << 20 };
static bool postmark(const Import *x, const char *s, i64 *when) {
    char line[1000];
    i64 t = 0;
    if (x->end - s < 5 || memcmp(s, "From ", 5)) return false;
    const char *next = memchr(s, '\n', (size_t)MIN(x->end - s, LINE_MOST));
    if (!next++) return false; // no postmark is so long
    if (!x->lax) { // most lines "From " are ordinary words: that they have no "00:00" is seen at once
        const char *c = s;
        do c = memchr(c + 1, ':', (size_t)(next - c - 1)); while (c && !(c[-1] >= '0' && c[-1] <= '9' && c + 1 < next && c[1] >= '0' && c[1] <= '9'));
        if (!c) return false;
    }
    if (!line_field(next, MIN(x->end, next + LINE_MOST)) && !(x->end - next > 6 && !memcmp(next, ">From ", 6))) return false;
    snprintf(line, sizeof line, "%.*s", (int)MIN(next - s - 5, (ptrdiff_t)sizeof line - 1), s + 5);
    for (char *c = line; *c; c++) if (*c == '\t' || *c == '\r' || *c == '\n') *c = ' ';
    const bool sure = mark_time(line, &t);
    if (when) *when = t;
    if (sure || !x->lax) return sure;
    const char *start = (const char *)x->f.p;
    return s == start || (s[-1] == '\n' && (s - start == 1 || s[-2] == '\n' || (s - start > 2 && s[-2] == '\r' && s[-3] == '\n')));
}
static bool head_field(const char *p, const char *end, const char *name, char *out, size_t size) { // the first of this name; one that goes over several lines as one
    const size_t n = strlen(name);
    for (const char *s = p, *next; s < end; s = next) {
        next = line_next(s, end);
        if (next - s <= (ptrdiff_t)n || s[n] != ':' || strncasecmp(s, name, n)) continue;
        while (next < end && (*next == ' ' || *next == '\t')) next = line_next(next, end);
        size_t k = 0;
        for (s += n + 1; s < next && k < size - 1; s++) if (*s != '\r' && *s != '\n' && (k || (*s != ' ' && *s != '\t'))) out[k++] = *s;
        while (k && out[k - 1] == ' ') k--;
        out[k] = 0;
        return true;
    }
    return false;
}
static const char *own_marks(const char *p, const char *end) { // behind those that mbox_write has put there; else p
    static const char *const OURS[] = {"X-Mozilla-Status: ", "Status: ", "X-Status: ", "Content-Length: "};
    const char *s = p;
    for (int i = 0; i < COUNT(OURS); i++, s = line_next(s, end)) if ((size_t)(end - s) < strlen(OURS[i]) || memcmp(s, OURS[i], strlen(OURS[i]))) return p;
    return s;
}
typedef struct { const char *p, *end, *next; i64 when; u32 flags; bool ours, dropped, open; } Piece; // next: the line "From " of the one behind it. open: it is larger than any server takes, and has not been read to its end
static const char *mark_next(Import *x, const char *s, const char *stop) { // the next line "From " that begins a letter, behind s; NULL: none before stop
    for (const char *e; s < stop; s = e - 6) {
        e = MIN(stop, s + WINDOW);
        if (!import_have(x, e + 2 * LINE_MOST)) return NULL;
        for (const char *t = s; (t = memmem(t, (size_t)(e - t), "\nFrom ", 6)); t++) if (postmark(x, t + 1, NULL)) return t + 1;
        if (e == stop) break;
    }
    return NULL;
}
static void piece_marks(Piece *l, const char *p, const char *body) { // read, starred, answered. A file that says nothing about it is an archive: read
    char v[1000];
    l->flags = F_SEEN;
    if (head_field(p, body, "X-Mozilla-Status", v, sizeof v) && strlen(v) == 4 && strspn(v, "0123456789abcdefABCDEF") == 4) {
        const unsigned long is = strtoul(v, NULL, 16), more = head_field(p, body, "X-Mozilla-Status2", v, sizeof v) ? strtoul(v, NULL, 16) : 0;
        l->flags = (is & 1 ? F_SEEN : 0) | (is & 2 ? F_ANSWERED : 0) | (is & 4 ? F_STAR : 0) | (is & 0x1000 ? F_FORWARDED : 0);
        l->dropped = is & 8 || more & 0x200000; // the second: in its copy of a mailbox on a server
        return;
    }
    const bool status = head_field(p, body, "Status", v, sizeof v) && *v && strspn(v, "RONUDT") == strlen(v); // others write "Status: open" there
    if (status) l->flags = strchr(v, 'R') ? F_SEEN : 0;
    if (head_field(p, body, "X-Status", v, sizeof v) && strspn(v, "ROAFDTNU") == strlen(v)) l->flags |= (strchr(v, 'F') ? F_STAR : 0) | (strchr(v, 'A') ? F_ANSWERED : 0);
    if (status || !head_field(p, body, "X-Gmail-Labels", v, sizeof v)) return;
    Buf b = {0};
    mime_words(v, strlen(v), &b);
    for (char *save, *w = b.p ? strtok_r(b.p, ",", &save) : NULL; w; w = strtok_r(NULL, ",", &save)) {
        while (*w == ' ') w++;
        if (str_eq(w, "Unread")) l->flags &= ~(u32)F_SEEN; else if (str_eq(w, "Starred")) l->flags |= F_STAR;
    }
    buf_free(&b);
}
static Piece piece_at(Import *x, const char *s) { // x->bad: it cannot be read, and nothing of this is true
    if (!import_have(x, s + HEAD_MOST + 2 * LINE_MOST)) return (Piece){s, s, s};
    const char *end = x->end, *top = line_next(s, end), *body = top;
    Piece l = {.p = own_marks(top, end)};
    postmark(x, s, &l.when);
    l.ours = l.p != top;
    for (const char *next; body < end && body - top < HEAD_MOST; body = next) { // to behind the first empty line. No header is a megabyte long
        next = line_next(body, end);
        if (line_empty(body, next)) { body = next; break; }
        if (body > top && postmark(x, body, NULL)) break;
    }
    piece_marks(&l, top, body);
    char v[24];
    const long long size = head_field(top, body, "Content-Length", v, sizeof v) && *v >= '0' && *v <= '9' ? atoll(v) : -1;
    if (size >= 0 && size <= end - body) { // only where it is true: another letter begins there, or nothing comes any more
        const char *t = body + size;
        const bool there = readable(x, t, MIN(end, t + 4 * LINE_MOST));
        x->bad |= !there;
        for (int empty = 0; empty < 3 && there; empty++) {
            if (t == end || ((t == body || t[-1] == '\n') && postmark(x, t, NULL))) {
                l.end = body + size, l.next = t;
                if (l.ours && !size && !empty && body - l.p > 1 && body[-1] == '\n') l.end -= body[-2] == '\r' ? 2 : 1; // there is no body: the empty line is not its own
                return l;
            }
            const char *next = line_next(t, end);
            if (!line_empty(t, next)) break;
            t = next;
        }
    }
    const char *t = body;
    const char *stop = end - l.p > x->most ? l.p + x->most : end;
    if (!(t < end && t > top && postmark(x, t, NULL))) t = mark_next(x, body - 1, stop);
    if (!t && stop < end) { l.open = true, l.end = l.next = MAX(stop - 6, body); return l; }
    l.end = l.next = t ? t : end;
    if (!x->tight && l.end - l.p > 1 && l.end[-1] == '\n') { // the empty line before the next one is not part of it
        if (l.end[-2] == '\n') l.end--; else if (l.end - l.p > 2 && l.end[-2] == '\r' && l.end[-3] == '\n') l.end -= 2;
    }
    return l;
}
static int mbox_habits(Import *x) { // how it was written; returns how many letters there are, -1: too large to count now
    enum { MOST = 200 << 20 };
    const char *all = x->end, *start = x->at;
    bool large = all - start > MOST;
    const double began = now_s();
    if (large) x->end = start + MOST;
    x->lax = !postmark(x, start, NULL);
    int n = 0, loose = 0, tight = 0;
    for (const char *s = start; s < x->end && !x->bad;) {
        if (now_s() - began > .4) { large = true; break; } // the window has to go on: what was seen so far is enough to know the habits
        const Piece l = piece_at(x, s);
        if (l.open) { // on to the next one, as import_letter does
            const char *t = NULL, *from = l.next, *stop = from;
            for (; !t && !x->bad && stop < x->end && now_s() - began < .4; from = stop - 6) stop = MIN(x->end, from + 8 * WINDOW), t = mark_next(x, from, stop);
            n++, large |= !t && stop < x->end;
            if (!t) break;
            s = t;
            continue;
        }
        n += !l.dropped && l.end - l.p >= 16;
        if (l.next < x->end) { if (l.next - l.p > 2 && l.next[-2] != '\n' && !(l.next[-2] == '\r' && l.next[-3] == '\n')) tight++; else loose++; }
        s = l.next;
        if (l.ours) continue;
        // A line "From " as it is: this writer changes none, or only those behind an empty line
        for (const char *t = l.p; (t = memmem(t, (size_t)(l.end - t), "\nFrom ", 6)); t++) x->bare[t > l.p && (t[-1] == '\n' || (t[-1] == '\r' && t - l.p > 1 && t[-2] == '\n'))] = true;
    }
    x->bare[0] |= x->bare[1];
    x->tight = tight > loose;
    x->end = all;
    x->over = false;
    return large ? -1 : n;
}
static void too_large(Import *x) { // for any server: it is not even laid into memory
    ImportDeed *d = &deeds.v[x->deed - 1];
    char t[200];
    d->read++, d->refused++;
    if (d->why) return;
    if (x->most == MOST_UNKNOWN) snprintf(t, sizeof t, "%s", tr("This file is too large for the server."));
    else snprintf(t, sizeof t, tr("This file is too large: the server takes at most %lld MB."), (long long)(x->most / 1000000));
    d->why = xstrdup(t);
}
static void import_letter(Import *x, Mailbox *b) {
    if (x->over) { // the rest of one that is too large
        const char *stop = MIN(x->end, x->at + 8 * WINDOW), *t = mark_next(x, x->at, stop);
        if (x->bad) return;
        x->at = t ? t : stop < x->end ? stop - 6 : x->end;
        x->over = !t && x->at < x->end;
        return;
    }
    const Piece l = piece_at(x, x->at);
    if (x->bad || !import_have(x, l.end)) return;
    ImportDeed *d = &deeds.v[x->deed - 1];
    x->at = l.next, x->over = l.open;
    if (!l.dropped && (l.open || l.end - l.p > x->most)) { too_large(x); return; }
    if (l.dropped) { d->dropped++; return; }
    Buf one = {0};
    bool empty = false;
    for (const char *s = l.p, *next; s < l.end; s = next) {
        next = line_next(s, l.end);
        const char *q = s;
        while (q < next && *q == '>') q++;
        const bool quoted = q > s && next - q >= 5 && !memcmp(q, "From ", 5) && (l.ours || !x->bare[empty]); // one ">" less, as mboxrd has it. mboxo leaves ">>From " as it was, and nothing in the file tells which of the two it is
        empty = line_empty(s, next);
        buf_add(&one, s + quoted, (size_t)(next - s - quoted));
    }
    if (one.n) import_one(x, one.p, one.n, b, l.flags, l.when, l.ours);
    buf_free(&one);
}
static int import_rest(const Import *x) { const ImportDeed *d = &deeds.v[x->deed - 1]; return MAX(d->all - d->read, 1); }
static void import_free_all(void) {
    while (imports.n) import_free(imports.v[0]);
    vec_free(&imports);
    vec_free(&importing);
    brought_base += brought.n;
    for (int i = 0; i < brought.n; i++) free(brought.v[i].jid);
    for (int i = 0; i < deeds.n; i++) free(deeds.v[i].where), free(deeds.v[i].why);
    for (int i = 0; i < over.said.n; i++) free(over.said.v[i]);
    vec_free(&brought); vec_free(&deeds); vec_free(&arrived.v); vec_free(&over.said);
    dict_free(&brought_by);
    if (arrived.timer) loop_cancel(arrived.timer);
    if (over.timer) loop_cancel(over.timer);
    arrived.timer = over.timer = 0;
}
static bool import_slice(Import *x) { // true: there is more
    Mailbox *b = box_get(x->box);
    const int from = deeds.v[x->deed - 1].read + deeds.v[x->deed - 1].dropped;
    x->safe = x->at; // it is looked at anew in every turn
    for (double until = now_s() + .006; b && !x->bad && x->at < x->end && !importing_full(b->account) && ((!from && !x->over && deeds.v[x->deed - 1].read + deeds.v[x->deed - 1].dropped < 20) || now_s() < until);) import_letter(x, b);
    return b && !x->bad && x->at < x->end;
}
static void import_go(Import *x) { // on with it, or it waits until the server has some of them (importing_less)
    const Mailbox *b = box_get(x->box);
    x->posted = !b || !importing_full(b->account);
    if (x->posted) loop_post(import_more, x);
}
static void import_more(void *user) {
    Import *x = NULL;
    for (int i = 0; i < imports.n; i++) if (imports.v[i] == user) x = imports.v[i];
    if (!x) return; // the model has ended
    if (import_slice(x)) import_go(x); else import_free(x);
}
static void look_around(Import *x, const Mailbox *b) { // what is in the mailbox
    int have = 0;
    for (int i = 1; i < m.n_em; i++) {
        if (!email_live(i)) continue;
        if (m.demo && m.em[i]->message_id) dict_set(&x->ids, jid_hash(0, m.em[i]->message_id), i);
        if (!email_in(m.em[i], b->id)) continue;
        have++;
        const u64 key = x->mbox ? email_key(m.em[i]) : 0;
        if (key && !dict_get(&x->here, key)) dict_set(&x->here, key, i);
    }
    const Account *a = account_of(b->account);
    x->look = !m.demo && (have < b->total || !a || a->state != ACC_OK);
}
bool mbox_begins(const void *p, size_t n) { // an empty line or two may stand before it (750)
    const char *s = p, *end = s + n;
    while (s < end && (*s == '\r' || *s == '\n')) s++;
    return end - s > 5 && !memcmp(s, "From ", 5);
}
// A .msg of Outlook is made an ordinary letter first, in a box and on a thread (files_read). It lies in memory like a file, and is imported as one
static Vec(struct { char *path; int fd; }) at_hand;
void *mail_import_read(const char *path) { return (void *)(intptr_t)(outlook_file(path) + 1); } // what mail_import_at_hand wants; NULL: it is none
void mail_import_at_hand(const char *path, void *read) {
    if (path) { vec_push(&at_hand, ((typeof(*at_hand.v)){xstrdup(path), (int)(intptr_t)read - 1})); return; }
    for (int i = 0; i < at_hand.n; i++) free(at_hand.v[i].path), close(at_hand.v[i].fd);
    vec_free(&at_hand);
}
bool mail_import(const char *path, int box, char err[256]) {
    char self[40];
    for (int i = 0; i < at_hand.n; i++) if (!strcmp(at_hand.v[i].path, path)) { snprintf(self, sizeof self, "/proc/self/fd/%d", at_hand.v[i].fd); path = self; break; }
    Mailbox *b = box_get(box);
    letters_brought = import_there = 0;
    if (!b) { snprintf(err, 256, "%s", tr("Choose a mailbox to import into.")); return false; }
    Map f = map_file(path);
    if (!f.p) { file_unread(path, err); return false; }
    if (outlook_begins(f.p, f.n)) { snprintf(err, 256, "%s", tr("This file could not be read.")); unmap(f); return false; } // it could not be made a letter
    Import *x = xcalloc(1, sizeof *x);
    const Account *whose = account_of(b->account);
    *x = (Import){.f = f, .fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK), .safe = (const char *)f.p, .most = whose && whose->max_file > 0 ? (ptrdiff_t)MIN(whose->max_file, (i64)1 << 30) : MOST_UNKNOWN, .at = (const char *)f.p, .end = (const char *)f.p + f.n, .box = box, .deed = deeds.n + 1, .mbox = mbox_begins(f.p, f.n)};
    while (x->at < x->end && (*x->at == '\r' || *x->at == '\n')) x->at++;
    look_around(x, b);
    vec_push(&deeds, ((ImportDeed){.reading = true, .box = box, .account = b->account, .all = x->mbox ? mbox_habits(x) : 1, .where = xstrdup(box_said(b))}));
    bool more = false;
    if (x->mbox) more = import_slice(x);
    else if (x->end - x->at > x->most) too_large(x), x->at = x->end;
    else if (import_have(x, x->end)) import_one(x, x->at, (size_t)(x->end - x->at), b, F_SEEN, 0, false), x->at = x->end;
    ImportDeed *d = &deeds.v[x->deed - 1];
    const bool any = more || d->read + d->dropped > 0;
    if (!any) snprintf(err, 256, "%s", x->bad ? tr("This file cannot be read.") : tr("There is no letter in this file.")), d->told = true;
    else if (d->up || more) { // else there is nothing new in it: see deeds_tell
        letters_brought = d->said = more && d->all < 0 ? -1 : d->up + (more ? MAX(d->all - d->read, 0) : 0);
        act_begin();
        change(K_IMPORT, x->deed, "");
        if (letters_brought < 0) act_end(tr("Imported letters into %s"), box_said(b));
        else if (letters_brought == 1) act_end(tr("Imported 1 letter into %s"), box_said(b));
        else act_end(tr("Imported %d letters into %s"), letters_brought, box_said(b));
    }
    if (any && more) { vec_push(&imports, x); import_go(x); } else import_free(x);
    if (imports_busy()) keep(KEEP_IMPORTS), keep_now();
    return any;
}

// Written beside its place, as "Inbox.mbox.part", and called what it is meant to be called once it is whole (410). The place was
// chosen by the person and is not ours, so all of it goes through run_outside
typedef enum { EXPORT_OPENS, EXPORT_WRITES, EXPORT_CLOSES } ExportStep;
typedef struct { Ints ids; int next; FILE *f; char *path, *part; bool mbox, single, broken, busy, stopped; ExportStep step; Buf b; char name[1200]; int num, account, whole, why; char err[256]; } Export; // busy: its file is being written, by a thread (loop_aside): a stick may hang. stopped: and then it goes. b: what is written next, name: into which file, if it is one of many; num: what an answer finds it by, as its address may be that of the next one; part: NULL: there is no room beside it; whole: letters written; broken: the file is worth nothing; err: what went wrong, said at the end
static Vec(Export *) exports; // that go on
static int exports_lost, export_last;
static bool export_gathers;
static int export_others;
void exports_other(int by) { export_others += by; }
void exports_gather(bool on) { export_gathers = on; }
int exports_busy(void) { return exports.n + export_gathers + export_others; }
int exports_bad(void) { return exports_lost; }
static void part_open(void *user) {
    Export *x = user;
    struct stat st;
    const bool plain = stat(x->path, &st) || S_ISREG(st.st_mode); // a device or a pipe is written as it is
    char name[4200];
    for (int i = 0; plain && !x->f && i < 100; i++) { // somebody else's file of this name stays
        if (i ? snprintf(name, sizeof name, "%s.part%d", x->path, i + 1) >= (int)sizeof name : snprintf(name, sizeof name, "%s.part", x->path) >= (int)sizeof name) break;
        x->f = fopen(name, "wxbe");
        if (x->f) fchmod(fileno(x->f), 0600), x->part = xstrdup(name);
        else if (errno != EEXIST) break;
    }
    if (!x->f && (!plain || errno == EACCES || errno == EPERM || errno == EROFS)) x->f = fopen(x->path, "wbe"); // only this one file may be written
    x->why = errno; // of this thread
}
static void part_named(void *user) {
    Export *x = user;
    if (!x->broken && rename(x->part, x->path)) x->broken = true, x->why = errno;
    if (x->broken) remove(x->part);
}
static void part_close(Export *x) { // whole, or gone. The stick's own time is this thread's: outside is only what has to do with the name
    if (!x->f) return;
    bool ok = !x->broken && !fflush(x->f) && !ferror(x->f) && (!x->part || !fsync(fileno(x->f)));
    x->why = errno;
    if (fclose(x->f) && ok) ok = false, x->why = errno; // a full disk may show only here
    x->f = NULL;
    x->broken = !ok;
    if (x->part) run_outside(part_named, x);
}
typedef struct { ExportDone done; void *user; char missing[256]; } Exporting;
static void export_saved(void *user, int why) {
    Exporting *x = user;
    if (why) errno = why, file_unwritten(x->missing);
    x->done(x->user, !why, x->missing);
    free(x);
}
void export_save(const char *path, Buf *data, const char *missing, ExportDone done, void *user) {
    Exporting *x = xcalloc(1, sizeof *x);
    *x = (Exporting){.done = done, .user = user};
    snprintf(x->missing, sizeof x->missing, "%s", missing);
    loop_save(path, data, 0600, export_saved, x);
}
static void export_run(void *user) { // by that thread: the window does not touch it meanwhile
    Export *x = user;
    errno = 0;
    if (x->step == EXPORT_OPENS && (x->mbox || x->single)) run_outside(part_open, x);
    else if (x->step == EXPORT_OPENS) x->why = make_dirs_chosen(x->path) ? 0 : errno ? errno : EIO;
    else if (x->step == EXPORT_CLOSES) part_close(x);
    else if (x->f) x->broken |= fwrite(x->b.p, 1, x->b.n, x->f) != x->b.n || ferror(x->f);
    else x->why = write_chosen(x->name, x->b.p ? x->b.p : "", x->b.n, 0600) ? 0 : errno ? errno : EIO;
}
static void export_ran(void *user);
static void export_next(Export *x);
static void export_go(Export *x, ExportStep step) { x->step = step, x->busy = true, loop_aside(export_run, export_ran, x); }
static void export_done(Export *x) {
    if (!x->whole) x->broken = true; // nothing came of it: no empty file. Where only some letters are missing the others are worth keeping, and it is said
    export_go(x, EXPORT_CLOSES);
}
static void export_free(Export *x) { vec_free(&x->ids); free(x->path); free(x->part); buf_free(&x->b); free(x); }
static void export_over(Export *x) {
    if (x->broken && !*x->err) errno = x->why, file_unwritten(x->err);
    exports_lost += *x->err != 0;
    for (int i = 0; i < exports.n; i++) if (exports.v[i] == x) { vec_del(&exports, i); break; }
    if (*x->err) account_say(account_of(x->account), x->err);
    export_free(x);
}
static void export_stop(Export *x) { // what is not whole goes
    snprintf(x->err, sizeof x->err, "-");
    x->stopped = true, x->account = 0, x->next = x->ids.n;
    if (!x->busy) x->broken = true, export_done(x);
}
static void export_ran(void *user) {
    Export *x = user;
    bool goes_on = false;
    for (int i = 0; i < exports.n; i++) goes_on |= exports.v[i] == x;
    if (!goes_on) { export_free(x); return; } // see exports_stop
    x->busy = false;
    buf_free(&x->b);
    if (x->step == EXPORT_CLOSES) { export_over(x); return; }
    if (x->stopped) x->broken = true;
    else if (x->step == EXPORT_OPENS ? !x->f && (x->mbox || x->single || x->why) : !x->f && x->why) { // the folder is gone, or nobody may write there
        errno = x->why, file_unwritten(x->err);
        if (x->step == EXPORT_OPENS) x->next = x->ids.n;
    }
    if (x->broken) x->next = x->ids.n; // the disk is full: no use going on
    export_next(x);
}
void exports_stop(void) { // the program ends: what is not whole goes, and answers that still come find nothing
    const bool through = loop_asides_end(2); // where a stick hangs a half one may stay, as .part
    while (exports.n) {
        Export *x = exports.v[0];
        vec_del(&exports, 0);
        if (!through && (x->busy || x->f)) continue; // that thread has it, or its file may lie where nothing answers
        x->broken |= !x->busy || x->step != EXPORT_CLOSES;
        part_close(x);
        if (!x->busy) export_free(x); // else export_ran does, should it still be called
    }
    export_gathers = false;
    vec_free(&exports);
}
int exports_from(int account) { // of its letters
    int n = 0;
    for (int i = 0; i < exports.n; i++) for (int k = exports.v[i]->next; k < exports.v[i]->ids.n; k++) {
        const Email *e = email_get(exports.v[i]->ids.v[k]);
        if (e && goes_with(e->account, account)) { n++; break; }
    }
    return n;
}
void exports_account_gone(int id) { // before its letters go: a file with some of them would look like all of them. The person has been told (account_lost), unless it was not their doing
    const Account *a = account_of(id);
    if (a && a->parent && exports_from(id)) account_say(account_of(a->parent), tr("Not every letter could be exported. Try again when the server can be reached."));
    for (int i = exports.n; i-- > 0;) {
        Export *x = exports.v[i];
        bool its = false;
        for (int k = x->next; k < x->ids.n && !its; k++) { const Email *e = email_get(x->ids.v[k]); its = e && goes_with(e->account, id); }
        if (its) export_stop(x);
    }
}
static void export_got(const void *p, size_t n, const char *err, void *user);
static void export_next(Export *x) {
    for (; x->next < x->ids.n && !email_live(x->ids.v[x->next]); x->next++) if (!x->stopped && !x->broken) snprintf(x->err, sizeof x->err, "%s", tr("Not every letter could be exported. Try again when the server can be reached.")); // it was there when this began, and has been deleted since, here or elsewhere
    if (x->next >= x->ids.n) { export_done(x); return; }
    mail_source(x->ids.v[x->next], export_got, (void *)(intptr_t)x->num);
}
// One letter, as mboxrd has it, to the byte as it came (750). Before its own header stand the marks that other programs look for, always these four in this
// order: by them we know our own when it comes back (own_marks). The length also says how it ends, which an mbox has no other way to tell
static void mbox_write(Buf *f, const Email *e, const char *p, size_t n) {
    const char *end = p + n, *first = n ? memchr(p, '\n', n) : NULL, *eol = first && first > p && first[-1] == '\r' ? "\r\n" : "\n";
    Buf b = {0};
    size_t body = 0;
    buf_add(&b, "", 0);
    for (const char *s = p, *next; s < end; s = next) {
        const char *q = s;
        next = line_next(s, end);
        while (q < next && *q == '>') q++;
        if (next - q >= 5 && !memcmp(q, "From ", 5)) buf_ch(&b, '>');
        buf_add(&b, s, (size_t)(next - s));
        if (!body && line_empty(s, next)) body = b.n;
    }
    time_t t = (time_t)CLAMP(e->date, 0, 253402300799);
    struct tm tm;
    char when[64];
    gmtime_r(&t, &tm);
    strftime(when, sizeof when, "%a %b %e %H:%M:%S %Y", &tm);
    const char *from = e->from.n ? e->from.v[0].email : NULL;
    const u32 is = e->flags;
    buf_fmt(f, "From %s %s%s", from && *from && !strpbrk(from, " \t\r\n") ? from : "MAILER-DAEMON", when, eol);
    buf_fmt(f, "X-Mozilla-Status: %04x%sStatus: %s%s", (is & F_SEEN ? 1u : 0) | (is & F_ANSWERED ? 2u : 0) | (is & F_STAR ? 4u : 0) | (is & F_FORWARDED ? 0x1000u : 0), eol, is & F_SEEN ? "RO" : "O", eol);
    buf_fmt(f, "X-Status: %s%s%sContent-Length: %zu%s", is & F_ANSWERED ? "A" : "", is & F_STAR ? "F" : "", eol, body ? b.n - body : 0, eol);
    buf_add(f, b.p, b.n);
    if (b.n && b.p[b.n - 1] != '\n') buf_str(f, eol);
    buf_str(f, eol);
    buf_free(&b);
}
static void export_got(const void *data, size_t n, const char *err, void *user) {
    Export *x = NULL;
    for (int i = 0; i < exports.n; i++) if (exports.v[i]->num == (int)(intptr_t)user) x = exports.v[i];
    if (!x || x->stopped || x->next >= x->ids.n) return;
    const char *p = data;
    const Email *e = email_get(x->ids.v[x->next++]);
    if (err || !e) {
        log_msg("export: %s", err ? err : "a letter is gone");
        snprintf(x->err, sizeof x->err, "%s", tr("Not every letter could be exported. Try again when the server can be reached."));
        export_next(x);
        return;
    }
    x->whole++;
    if (x->mbox) mbox_write(&x->b, e, p, n);
    else buf_add(&x->b, p, n);
    if (!x->mbox && !x->single) {
        char *name = x->name;
        int k = snprintf(name, sizeof x->name, "%s/", x->path), start = k;
        for (const char *s = e->subject; *s && k < start + 80; s++) name[k++] = (u8)*s < ' ' || strchr("/\\:*?\"<>|", *s) ? '-' : *s;
        while (k > start && (name[k - 1] & 0xC0) == 0x80) k--; // may have cut a character
        if (k > start && (u8)name[k - 1] >= 0xC0) k--;
        if (k > start && name[start] == '.') name[start] = '-';
        snprintf(name + k, sizeof x->name - (size_t)k, " %d.eml", e->id);
    }
    export_go(x, EXPORT_WRITES);
}
bool mail_export(const int *emails, int n, const char *path, bool mbox, char err[256]) {
    if (n < 1) { snprintf(err, 256, "%s", tr("Choose a letter first.")); return false; }
    Export *x = xcalloc(1, sizeof *x);
    x->mbox = mbox, x->num = ++export_last;
    for (int i = 0; i < n && !x->account; i++) if (email_known(emails[i])) x->account = m.em[emails[i]]->account;
    x->single = !mbox && n == 1;
    x->path = xstrdup(path);
    bool any = false;
    for (int i = 0; i < n && !any; i++) any = email_live(emails[i]);
    if (!any) { snprintf(err, 256, "%s", n == 1 ? tr("This letter is gone.") : tr("Not every letter could be exported. Try again when the server can be reached.")); export_free(x); return false; } // what lies there stays as it is
    for (int i = 0; i < n; i++) vec_push(&x->ids, emails[i]); // also one that has gone since it was chosen: it is said that it is missing (export_next)
    vec_push(&exports, x);
    export_go(x, EXPORT_OPENS);
    return true;
}

// ── Templates ───────────────────────────────────────────────────
static Vec(Template *) templates;
static int template_last;
static Template *template_get(int id) { for (int i = 0; i < templates.n; i++) if (templates.v[i]->id == id) return templates.v[i]; return NULL; }
static void *kt_get(int id) { return template_get(id); }
static void *kt_copy(const void *p) {
    const Template *t = p;
    Template *c = xmalloc(sizeof *c);
    *c = (Template){xstrdup(t->name), xstrdup(t->subject), xstrdup(t->html), xstrdup(t->shortcut), t->id};
    return c;
}
static void kt_free(void *p) { Template *t = p; free(t->name); free(t->subject); free(t->html); free(t->shortcut); free(t); }
static void kt_put(int id, const void *from, const void *to) {
    (void)from;
    int at = 0;
    while (at < templates.n && templates.v[at]->id < id) at++;
    bool have = at < templates.n && templates.v[at]->id == id;
    if (have) after_frame(kt_free, templates.v[at]);
    if (!to) { if (have) vec_del(&templates, at); }
    else {
        if (!have) { vec_push(&templates, NULL); memmove(templates.v + at + 1, templates.v + at, (size_t)(templates.n - 1 - at) * sizeof *templates.v); }
        templates.v[at] = kt_copy(to);
        templates.v[at]->id = id;
    }
    keep(KEEP_TEMPLATES);
    touch(CH_SETTINGS);
}
const KindInfo kind_template = {kt_get, kt_copy, kt_free, kt_put};
int template_count(void) { return templates.n; }
Template *template_at(int i) { return i >= 0 && i < templates.n ? templates.v[i] : NULL; }
int template_save(int id, const char *name, const char *subject, const char *html, const char *shortcut) {
    bool fresh = !template_get(id);
    if (fresh) id = ++template_last;
    Template t = {xstrdup(name), xstrdup(subject), xstrdup(html), xstrdup(shortcut), id};
    act_begin();
    change(K_TEMPLATE, id, &t);
    act_end(fresh ? tr("Added the template %s") : tr("Changed the template %s"), t.name);
    free(t.name); free(t.subject); free(t.html); free(t.shortcut);
    return id;
}
void template_delete(int id) {
    Template *t = template_get(id);
    if (!t) return;
    char *name = xstrdup(t->name);
    act_begin();
    change(K_TEMPLATE, id, NULL);
    act_end(tr("Deleted the template %s"), name);
    free(name);
}
void templates_reset(void) {
    for (int i = 0; i < templates.n; i++) after_frame(kt_free, templates.v[i]);
    vec_free(&templates);
    template_last = 0;
}
void templates_save(JW *w) {
    jw_kint(w, "next", template_last);
    jw_key(w, "templates");
    jw_arr(w);
    for (int i = 0; i < templates.n; i++) {
        const Template *t = templates.v[i];
        jw_obj(w);
        jw_kint(w, "id", t->id); jw_kstr(w, "name", t->name); jw_kstr(w, "subject", t->subject); jw_kstr(w, "html", t->html); jw_kstr(w, "shortcut", t->shortcut);
        jw_end_obj(w);
    }
    jw_end_arr(w);
}
void templates_load(const Json *j) {
    for (const Json *t = json_get(j, "templates") ? json_get(j, "templates")->child : NULL; t; t = t->next) {
        int id = (int)json_int(t, "id", 0);
        bool there = false;
        for (int i = 0; i < templates.n; i++) there |= str_eq(templates.v[i]->name, json_str(t, "name")) && str_eq(templates.v[i]->html, json_str(t, "html"));
        if (there) continue; // read a second time, see model_kept_again
        if (id <= template_last) id = template_last + 1;
        Template *n = xmalloc(sizeof *n);
        *n = (Template){xstrdup(json_str(t, "name")), xstrdup(json_str(t, "subject")), xstrdup(json_str(t, "html")), xstrdup(json_str(t, "shortcut")), id};
        vec_push(&templates, n);
        template_last = id;
    }
    template_last = MAX(template_last, (int)json_int(j, "next", 0));
}
