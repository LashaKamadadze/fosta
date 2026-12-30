// Writing: drafts that show in their mailbox as they grow, the outbox, answers
// and forwards, templates, and mail from and to files.
#include "crypto/crypto.h"
#include "mail/model.h"
#include "mail/draft_json.h"
#include "mail/jmap_map.h"
#include "html/html.h"
#include "pim/pim.h"
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>

// ── Drafts as values ────────────────────────────────────────────
static void outfile_free(OutFile *f) { free(f->name); free(f->type); free(f->cid); free(f->path); free(f->blob); free(f->error); free(f->kept); buf_free(&f->data); }
static char *dup(const char *s) { return s ? xstrdup(s) : NULL; }
void draft_copy(Draft *to, const Draft *d) {
    Draft c = *d;
    c.identity = dup(d->identity); c.subject = dup(d->subject); c.html = dup(d->html); c.text = dup(d->text); c.sealed = dup(d->sealed); c.mark = dup(d->mark);
    c.to = c.cc = c.bcc = c.reply_to = (Addrs){0};
    addrs_copy(&c.to, &d->to); addrs_copy(&c.cc, &d->cc); addrs_copy(&c.bcc, &d->bcc); addrs_copy(&c.reply_to, &d->reply_to);
    memset(&c.files, 0, sizeof c.files);
    for (int i = 0; i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        float done = f->blob || f->progress >= 1 ? f->progress : 0; // an upload under way belongs to the draft it began in: a copy has to begin its own
        OutFile n = {dup(f->name), dup(f->type), dup(f->cid), dup(f->path), {0}, dup(f->blob), f->size, done, dup(f->error), f->blob_in, dup(f->kept)};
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
typedef struct { Draft *d; char *name; u64 size; int id, account, taken; } Upload; // taken: a number of draft_take_back
static Vec(Upload *) uploads;
static void uploads_leave(const Draft *d) { for (int i = 0; i < uploads.n; i++) if (uploads.v[i]->d == d) uploads.v[i]->d = NULL; }
void draft_free(Draft *d) {
    if (!d) return;
    uploads_leave(d);
    addrs_free(&d->to); addrs_free(&d->cc); addrs_free(&d->bcc); addrs_free(&d->reply_to);
    free(d->identity); free(d->subject); free(d->html); free(d->text); free(d->sealed); free(d->mark);
    for (int i = 0; i < d->files.n; i++) outfile_free(&d->files.v[i]);
    vec_free(&d->files);
    *d = (Draft){0};
}
static OutFile *upload_file(const Upload *u) { // the composer may have moved or removed it
    if (!u->d || u->d->id != u->id || u->d->account != u->account) return NULL; // a blob of one account means nothing in another
    for (int i = 0; i < u->d->files.n; i++) {
        OutFile *f = &u->d->files.v[i];
        if (!f->blob && f->size == u->size && str_eq(f->name, u->name)) return f;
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
        if (blob) { set_str(&f->blob, blob); f->blob_in = u->account; f->progress = 1; }
        if (err) set_str(&f->error, err);
    }
    if (blob || err) {
        for (int i = 0; i < uploads.n; i++) if (uploads.v[i] == u) { vec_del(&uploads, i); break; }
        free(u->name); free(u);
    }
    touch(CH_OUTBOX);
}
// Files are read by a thread of their own; they can be large and lie on slow disks
typedef struct { char *path, *type; int account; Upload *up; Buf data; char err[256]; } Reading;
static void upload_start(int account, const Buf *data, const char *type, Upload *u) {
    if (m.demo) demo_upload(data->p, data->n, uploaded, u);
    else engine_upload(account, data->p, data->n, type, uploaded, u);
}
static void read_done(void *user) {
    Reading *r = user;
    if (*r->err || !m.ready || !r->up->d) uploaded(NULL, r->err, 0, r->up);
    else upload_start(r->account, &r->data, r->type, r->up);
    buf_free(&r->data);
    free(r->path); free(r->type); free(r);
}
static void *read_run(void *user) {
    Reading *r = user;
    struct stat st;
    enum { MOST = 1 << 30 }; // servers take far less; they say so themselves
    if (stat(r->path, &st) || !S_ISREG(st.st_mode)) snprintf(r->err, sizeof r->err, "%s", tr("This file cannot be read."));
    else if (st.st_size > MOST) snprintf(r->err, sizeof r->err, "%s", tr("This file is too large to send by mail."));
    else if (!read_file(r->path, &r->data)) file_unread(r->path, r->err);
    loop_post(read_done, r);
    return NULL;
}
void draft_attach(Draft *d, int file) {
    if (file < 0 || file >= d->files.n) return;
    if (!d->id) d->id = temp_next();
    OutFile *f = &d->files.v[file];
    set_str(&f->error, NULL);
    f->progress = 0;
    if (!f->type) f->type = xstrdup("application/octet-stream");
    struct stat st;
    if (f->data.n) f->size = f->data.n;
    else if (f->path && !stat(f->path, &st)) f->size = (u64)st.st_size;
    if (d->encrypt) { // it goes inside the finished letter, and never by itself
        f->progress = 1;
        if (f->path && !f->data.n && stat(f->path, &st)) set_str(&f->error, tr("This file cannot be read"));
        return;
    }
    Upload *u = xcalloc(1, sizeof *u);
    *u = (Upload){d, dup(f->name), f->size, d->id, d->account};
    vec_push(&uploads, u);
    if (f->data.n || !f->path) { upload_start(d->account, &f->data, f->type, u); return; }
    Reading *r = xcalloc(1, sizeof *r);
    r->path = xstrdup(f->path); r->type = xstrdup(f->type); r->account = d->account; r->up = u;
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
    Account *a = account_of(account);
    if (!a || !a->identities.n) return NULL;
    for (int i = 0; i < a->identities.n; i++) if (str_eq(a->identities.v[i].id, id)) return &a->identities.v[i];
    return &a->identities.v[0];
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
    Identity *who = identity_of(d->account, d->identity);
    Account *a = account_of(d->account);
    // What it was a moment ago may be on the screen: it goes away together
    Email *was = xcalloc(1, sizeof *was);
    was->from = e->from; was->to = e->to; was->cc = e->cc; was->bcc = e->bcc; was->reply_to = e->reply_to; was->preview = e->preview;
    memcpy(&was->files, &e->files, sizeof was->files);
    e->from = e->to = e->cc = e->bcc = e->reply_to = (Addrs){0};
    memset(&e->files, 0, sizeof e->files);
    after_frame(email_old, was);
    if (who) addr_push(&e->from, who->name, who->email);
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
    e->flags = (e->flags & ~(u32)F_ATTACH) | F_SEEN;
    for (int i = 0; i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        char part[16];
        snprintf(part, sizeof part, "%d", i + 2);
        Attachment x = {xstrdup(part), dup(f->blob), dup(f->name), dup(f->type), dup(f->cid), f->size, f->cid != NULL};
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
static int take_back(int account, int draft_email, int id, const char *mark);
typedef struct { int id, email; Draft last; bool dirty; int waiting, timer; } Open; // email: its place in the drafts mailbox
static Vec(Open *) opened;
static Open *open_find(int id) { for (int i = 0; i < opened.n; i++) if (opened.v[i]->id == id) return opened.v[i]; return NULL; }
static void open_drop(Open *o) {
    for (int i = 0; i < opened.n; i++) if (opened.v[i] == o) { vec_del(&opened, i); break; }
    if (o->timer) loop_cancel(o->timer);
    draft_free(&o->last);
    free(o);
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
    send_op(op);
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
        if (is != d->files.v[i].blob) set_str(&d->files.v[i].blob, is), any = true;
    }
    return any;
}
static void draft_moved(Draft *d) { // the sender is another account now: what was saved in the old one goes from there
    Open *o = open_find(d->id);
    const Email *e = email_get(o ? o->email : d->draft_email);
    int was = e ? e->account : o ? o->last.account : d->account;
    if (was == d->account) return;
    int before = d->id;
    take_back(was, d->draft_email, before, d->mark);
    d->draft_email = 0;
    free(d->mark);
    d->mark = NULL;
    draft_name(d);
    d->id = temp_next(); // the old name still means the old one, until its last version is gone
    for (int i = 0; i < uploads.n; i++) if (uploads.v[i]->d == d && uploads.v[i]->id == before) uploads.v[i]->id = d->id;
}
void draft_save(Draft *d) {
    if (!account_of(d->account)) return;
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
    account_say(account_of(account), why);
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
    else if (d->mark && !mark_unused(d->mark, false)) draft_take_back(d); // saved by an earlier run, and not here yet
    draft_free(d);
}
// What was ordered lies with the kernel, and a power cut takes that. So after everything that decides where a letter goes (sent, taken back, sent again,
// let be, encrypted from now on) it is brought to the disk at once. Nobody at the window waits for that, nor for the worker of the account, which may be
// busy with a request for a minute: a thread of its own does it
static pthread_mutex_t disk_lock = PTHREAD_MUTEX_INITIALIZER;
static bool disk_runs, disk_wanted;
static void *disk_run(void *user) {
    for (;;) {
        pthread_mutex_lock(&disk_lock);
        disk_runs = disk_wanted;
        disk_wanted = false;
        const bool go = disk_runs;
        pthread_mutex_unlock(&disk_lock);
        if (!go) return user;
        mail_to_disk();
    }
}
static void disk_soon(void) {
    pthread_mutex_lock(&disk_lock);
    const bool starts = !disk_runs;
    disk_runs = disk_wanted = true; // one that runs looks again
    pthread_mutex_unlock(&disk_lock);
    pthread_t t;
    if (starts && pthread_create(&t, NULL, disk_run, NULL)) disk_run(NULL); // no thread to be had: then the window waits, rather than a letter that is only half certain
    else if (starts) pthread_detach(t);
}
static int take_back(int account, int draft_email, int id, const char *mark) {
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
        if (u->id != id || !id || u->account != account) continue;
        u->d = NULL;
        u->taken = number;
        if (!m.demo) engine_upload_stop(account, u);
    }
    if (!account_of(account) || (!e && !id && !mark)) return 0;
    if (unsaved) return number;
    Op *op = op_new(OP_WITHDRAW, account); // also versions that wait, or are on their way just now
    op->draft_id = id;
    op->name = dup(mark);
    op->temp = number;
    if (e) op_id(op, &op->jids, &op->n, e->account, e->jid);
    send_op(op);
    if (!m.demo) disk_soon();
    if (!e) return number;
    int gone = e->id;
    email_hide(e, true);
    email_purge(gone);
    return number;
}
bool draft_was_sealed(const char *mark) { return mark && !m.demo && engine_was_sealed(mark); }
int draft_take_back(Draft *d) {
    if (d->encrypt && d->mark && !m.demo) engine_sealed(d->mark); // the copy of the letter may still say that it is open
    int number = take_back(d->account, d->draft_email, d->id, d->mark);
    d->draft_email = d->id = 0;
    free(d->mark);
    d->mark = NULL; // what is saved from here on is another letter to the server
    draft_name(d);
    return number;
}
int draft_take_back_mark(int account, const char *mark) { return take_back(account, 0, 0, mark); }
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
bool draft_from_email(int id, Draft *out) {
    Email *e = email_get(id);
    if (!e) return false;
    for (int i = 0; i < opened.n; i++) if (opened.v[i]->email == id) { draft_copy(out, &opened.v[i]->last); return true; }
    if (e->body != BODY_READY) mail_want_body(id); // here at once when it was made here
    if (e->body != BODY_READY) return false;
    *out = (Draft){.id = temp_next(), .account = e->account, .draft_email = id, .plain = !e->html && e->text, .send_at = e->send_at, .mark = mark_in(e->message_id)};
    out->redirect = out->mark && *out->mark == 'r';
    Account *a = account_of(e->account);
    for (int i = 0; a && e->from.n && i < a->identities.n; i++)
        if (str_ieq(a->identities.v[i].email, e->from.v[0].email)) { out->identity = dup(a->identities.v[i].id); break; }
    addrs_copy(&out->to, &e->to); addrs_copy(&out->cc, &e->cc); addrs_copy(&out->bcc, &e->bcc); addrs_copy(&out->reply_to, &e->reply_to);
    out->subject = xstrdup(e->subject);
    out->html = dup(e->html);
    out->text = dup(e->text);
    for (int i = 0; i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        OutFile n = {.name = dup(f->name), .type = dup(f->type), .cid = dup(f->cid), .blob = dup(f->blob), .size = f->size, .progress = 1, .blob_in = e->account};
        vec_push(&out->files, n);
    }
    if (own_account(e->account) != e->account) { // a draft in somebody else's mailbox: gone on with as a letter of our own, and theirs stays as it is
        out->account = own_account(e->account);
        out->draft_email = 0;
        set_str(&out->mark, NULL); set_str(&out->identity, NULL);
        out->identity = identity_for(e);
        addrs_free(&out->reply_to);
        return true;
    }
    // The letter it answers: the newest one before it in its conversation
    const TNode *t = &m.th[e->thread];
    for (int i = 0; i < t->n; i++) {
        const Email *r = m.em[thread_ids(t)[i]];
        if (r != e && !(r->flags & F_DRAFT) && (!e->in_reply_to || str_eq(r->message_id, e->in_reply_to))) out->reply_to_email = r->id;
    }
    return true;
}

// ── The outbox ──────────────────────────────────────────────────
// The engine holds a letter until its time; here is the list of what waits.
typedef struct { int id, temp; Draft d; i64 when; bool filed, sent_off, failed, doubt, old; char *error, *to, *answers, *forwards; int answers_in, forwards_in, shown; bool linked, arrived, undone, begun, partly, there; char *as; i64 made; int finished; } Out; // begun: it leaves in several parts, and somebody has one; partly: To and Cc have it, only copies for Bcc are in doubt, and shown is the letter that lies in Sent, by its id "as"; there: this run has seen it, so when it is gone somebody has deleted it; finished: the number under which it came into doubt last, by which the engine has its finished message; undone: taken back in the moment the program ended; filed: the person has let it be, and it is on its way into Sent: it waits for nobody any more; shown: its email; linked: that lies in the conversation it answers; arrived: the server's own is here instead; old: from an earlier run, and then the jids of what it answers and forwards, and in which accounts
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
        for (int k = 0; d && k < d->files.n; k++) if (str_eq(d->files.v[k].blob, names[i])) { set_str(&d->files.v[k].blob, names[i + 1]); break; }
        for (int k = 0; e && k < e->files.n; k++) if (str_eq(e->files.v[k].blob, names[i])) { set_str(&e->files.v[k].blob, names[i + 1]); break; }
        if (!e || !held) continue;
        for (int k = 0; k < named.n; k++) if (named.v[k].email == e->id && str_eq(named.v[k].is, names[i])) set_str(&named.v[k].is, names[i + 1]);
        vec_push(&named, ((Named){e->id, xstrdup(names[i]), xstrdup(names[i + 1])}));
    }
    if (e) touch(CH_BODY);
}
static void link_json(JW *w, const char *key, const char *key_in, int email, const char *before, int before_in) {
    const Email *e = email_get(email);
    if (e || before) { jw_kstr(w, key, e ? e->jid : before); jw_kint(w, key_in, e ? e->account : before_in); }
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
    free(o->error); free(o->to); free(o->answers); free(o->forwards); free(o->as); free(o);
}
static void finished_gone(Out *o) { // the person has decided, and it is done
    if (o->finished && !m.demo) engine_finished_gone(o->d.account, o->finished);
    o->finished = 0;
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
    Map file = f && f->path ? map_file(f->path) : (Map){0};
    char err[256] = "";
    if (!file.p) { if (f && f->path) file_unread(f->path, err); else snprintf(err, sizeof err, "%s", tr("This file cannot be read.")); }
    fn(file.p, file.n, *err ? err : NULL, user);
    unmap(file);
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
            vec_push(&known_own, e->id);
            return;
        }
        // In doubt, and there it lies in Sent, no draft any more: the server puts it there when it has sent it, so it went out after
        // all. Not where copies for Bcc go by the same name. One that was refused stays what it is, whatever comes
        if (!o->doubt || o->begun || (o->d.encrypt && o->d.bcc.n) || !email_in_role(e, ROLE_SENT)) continue;
        if (!engine_goes_by(e->account, o->temp, e->message_id) && !engine_goes_by(e->account, o->finished, e->message_id)) continue;
        out_unshow(o);
        vec_push(&known_own, e->id);
        if (o->d.mark && !o->d.encrypt) draft_take_back_mark(o->d.account, o->d.mark); // no op will end this letter any more: its older versions among the drafts go here (528)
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
static Op *out_order(const Out *o) {
    Op *op = op_new(o->filed ? OP_FILED : OP_SEND, o->d.account);
    op->temp = o->temp;
    op->draft = xcalloc(1, sizeof *op->draft);
    draft_copy(op->draft, &o->d);
    draft_lines(op->draft);
    op->draft->send_at = o->filed || o->when > clock_now() ? o->when : 0;
    if (o->d.sealed) op->json = xstrdup(o->d.sealed);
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
typedef struct { int rev, files, sent, kept; } Posted;
static void posted_key(const char *letter, char out[40]) { snprintf(out, 40, "op-posted/%s", letter); }
static bool posted_get(const char *letter, Posted *p) { // false: nothing is written about it
    char key[40];
    posted_key(letter, key);
    char *s = *letter ? engine_load_blob(key) : NULL;
    long long since;
    Posted is = {0};
    const bool there = s && sscanf(s, "%lld %d %d %d %d", &since, &is.rev, &is.files, &is.sent, &is.kept) >= 3;
    if (there) *p = is;
    free(s);
    return there;
}
static void posted_text(Posted p, char out[80]) { snprintf(out, 80, "%lld %d %d %d %d", (long long)clock_now(), p.rev, p.files, p.sent, p.kept); }
static void posted_put(const char *letter, Posted p) {
    char key[40], text[80];
    posted_key(letter, key), posted_text(p, text);
    engine_save_blob(key, text);
}
static bool pasted(const Draft *d) { bool any = false; for (int i = 0; i < d->files.n; i++) any |= !d->files.v[i].blob && d->files.v[i].data.n; return any; }
static void out_push_posted(Out *o) {
    char key[40], text[80];
    if (m.demo || !*o->d.letter) { out_push(o); return; }
    posted_key(o->d.letter, key), posted_text((Posted){o->d.rev, pasted(&o->d), o->d.rev, o->d.files.n}, text);
    engine_push_with(out_order(o), key, text);
}
static void posted_not(const Out *o, Op *op) { // op: what takes it back, or NULL
    char key[40], text[80];
    posted_key(o->d.letter, key), posted_text((Posted){-1, 0, o->d.rev, o->d.files.n}, text);
    if (op && *o->d.letter && !m.demo) engine_push_with(op, key, text);
    else if (op) send_op(op);
    else if (*o->d.letter && !m.demo) engine_save_blob(key, text);
    if (!m.demo) disk_soon();
}
bool mail_outbox_has(const char *letter) {
    for (int i = 0; i < outbox.n; i++) if (*letter && str_eq(outbox.v[i]->d.letter, letter)) return true;
    return false;
}
void mail_posted_whole(const char *letter) {
    Posted p;
    if (m.demo || !posted_get(letter, &p) || !p.files) return;
    p.files = 0;
    posted_put(letter, p);
}
static void back_gone(const Out *o) { if (*o->d.letter && !m.demo) engine_back_gone(o->d.letter, o->d.rev, o->d.files.n); }
void mail_back_gone(const char *letter) {
    Posted p;
    if (m.demo || !posted_get(letter, &p) || p.rev >= 0 || !p.kept) return;
    engine_back_gone(letter, p.sent, p.kept);
    p.kept = 0;
    posted_put(letter, p);
}
// A letter comes back with its files. Those that are gone where they were have been copied when it was sent
static void files_back(Draft *d) {
    for (int i = 0; i < d->files.n && *d->letter && !m.demo; i++) {
        OutFile *f = &d->files.v[i];
        if (f->data.n || !f->size || (f->path && !stat(f->path, &(struct stat){0})) || (!f->path && f->blob)) continue;
        set_str(&f->path, NULL);
        if (f->blob && !d->sign && !d->encrypt) continue; // the server has it. Of one that went out finished the open draft is gone, and its files with it
        char name[80];
        Buf b = {0};
        kept_back_name(d->letter, d->rev, i, name);
        buf_fmt(&b, "#kept/%s", name);
        free(f->blob);
        f->blob = b.p, f->blob_in = d->account, f->progress = 1;
    }
}
// The same for a copy that the composer left when it was sent: it has the paths only. No other version: a file that was exchanged since would go under
// the name of the other one
void mail_files_back(Draft *copy) {
    Posted p;
    if (!m.demo && posted_get(copy->letter, &p) && p.rev < 0 && p.sent == copy->rev && p.kept == copy->files.n) files_back(copy);
}
static void out_over(Out *o) { // brought back by an earlier run that ended too soon, here and in the composer
    out_unshow(o);
    finished_gone(o);
    out_drop(o);
    keep(KEEP_OUTBOX);
    touch(CH_OUTBOX);
}
static bool same_as(const Draft *a, const Draft *b) { return *a->letter && *b->letter ? str_eq(a->letter, b->letter) : a->mark && str_eq(a->mark, b->mark); } // by the mark only what an earlier version of the program has written
bool mail_posted(const Draft *copy) {
    Out *o = NULL;
    for (int i = 0; i < outbox.n && !m.demo; i++) {
        const Draft *d = &outbox.v[i]->d;
        if (same_as(d, copy)) o = outbox.v[i];
    }
    if (o && o->undone && copy->rev >= o->d.rev) { out_over(o); return false; } // its mark may be an older one than the copy's: Encrypt gives a new one
    if (o && o->undone) return true;
    Posted p = {.rev = o ? o->d.rev : 0, .files = o && pasted(copy)}; // an earlier version of the program has written nothing about it
    if (m.demo || (!posted_get(copy->letter, &p) && !o) || p.rev < 0) return false;
    const bool newer = copy->rev > p.rev; // it had been taken back, and more was written
    if (!newer && !p.files) return true;
    const bool back = o && mail_unsend(o->id, NULL);
    if (back) mail_have_again(mail_taken_back()); // this copy is on the disk
    return !back && !newer;
}
static void hide_draft(const Draft *d, bool hide) {
    Email *e = d->draft_email > 0 && d->draft_email < m.n_em ? m.em[d->draft_email] : NULL;
    if (e && e->flags & F_DRAFT) email_hide(e, hide);
}
static void undone_gone(const Draft *d);
int mail_send(const Draft *d, double undo_seconds) {
    if (!account_of(d->account)) return 0;
    Out *o = xcalloc(1, sizeof *o);
    i64 now = clock_now();
    draft_copy(&o->d, d);
    if (o->d.send_at && o->d.send_at <= now) o->d.send_at = 0;
    if (!o->d.id) o->d.id = temp_next();
    o->id = o->temp = temp_next();
    o->made = now;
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
static TakenBack unsend_no;
const char *mail_unsend_why(void) {
    return unsend_no == TAKEN_NO_LINE ? tr("The server has this letter and will send it at its time. Without a connection it cannot be taken back.")
         : unsend_no == TAKEN_TOO_LATE ? tr("It is just being sent, and cannot be taken back any more.") : tr("Too late: the letter has been sent.");
}
bool mail_unsend(int id, Draft *out) {
    Out *o = out_find(id);
    unsend_no = o && !o->sent_off && !o->filed && !o->failed && !o->partly ? TAKEN_TOO_LATE : TAKEN; // it is on its way, and nobody knows yet whether it gets there (560)
    if (o && (o->partly || (o->begun && (o->doubt || !o->failed)))) return false; // somebody has it, and the rest goes too
    if (!o || o->sent_off || o->filed || (!o->failed && o->when <= clock_now() && !out_offline(o))) return false;
    TakenBack how = m.demo || o->failed ? TAKEN : engine_take_back(o->d.account, o->temp); // decided here, against the thread that sends
    if (how != TAKEN) { unsend_no = how; return false; }
    if (!m.demo) undone_keep(o), o->finished = 0;
    Op *op = o->failed ? NULL : op_new(OP_UNSEND, o->d.account);
    if (op) op->temp = o->temp;
    posted_not(o, op);
    out_unshow(o);
    hide_draft(&o->d, false);
    if (o->d.remind_at) remind_forget(o->d.account, o->d.subject ? o->d.subject : "", o->when);
    out_link(o);
    finished_gone(o);
    if (out) { *out = o->d; o->d = (Draft){0}; set_str(&out->sealed, NULL); files_back(out); } // moved, not copied: attachments can be large
    out_drop(o);
    keep(KEEP_OUTBOX);
    touch(CH_OUTBOX);
    return true;
}
static OutItem out_item(const Out *o) {
    int state = o->failed ? 2 : o->when <= clock_now() ? 1 : o->d.send_at ? 3 : 0;
    return (OutItem){o->id, o->d.subject && *o->d.subject ? o->d.subject : tr("(no subject)"), o->to, o->when, state, o->error, o->shown, out_offline(o), o->failed && (o->doubt || o->partly), o->partly || (o->begun && (o->doubt || !o->failed))};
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
    for (int i = 0; email > 0 && i < outbox.n; i++) if (outbox.v[i]->shown == email && !outbox.v[i]->filed && !outbox.v[i]->partly) return out_item(outbox.v[i]);
    return (OutItem){0};
}
void outbox_retry(int id) {
    Out *o = out_find(id);
    if (!o || !o->failed) return;
    o->failed = o->doubt = false;
    set_str(&o->error, NULL);
    o->temp = temp_next();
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
int account_unsent(int id, const int *open, int n) {
    int k = 0;
    for (int i = 0; i < outbox.n; i++) k += goes_with(outbox.v[i]->d.account, id) && !outbox.v[i]->filed && !outbox.v[i]->partly;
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
    if (any) keep(KEEP_OUTBOX), touch(CH_OUTBOX);
}
void outbox_let_be(int id) {
    Out *o = out_find(id);
    if (!o || !o->failed || !(o->doubt || o->partly)) return;
    if (o->partly) { out_forget(o); return; }
    o->failed = o->doubt = false;
    o->filed = true;
    set_str(&o->error, NULL);
    o->d.send_at = 0;
    out_link(o);
    if (!o->d.draft_email) o->d.draft_email = draft_find(o->d.account, o->d.mark); // after a restart
    hide_draft(&o->d, true);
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
static void undone_once(void) {
    for (int i = outbox.n; i-- > 0;) {
        Out *o = outbox.v[i];
        bool old = false;
        for (int j = 0; j < outbox.n && o->undone && *o->d.letter; j++) {
            const Out *x = outbox.v[j];
            if (x != o && str_eq(x->d.letter, o->d.letter)) old |= x->d.rev != o->d.rev ? x->d.rev > o->d.rev : !x->undone || j > i;
        }
        if (!old) continue;
        out_unshow(o);
        finished_gone(o);
        out_drop(o);
        keep(KEEP_OUTBOX);
    }
}
void model_called_off(int temp) { // as it would have been read (outbox_load): so an open copy of the letter and this one know each other (585)
    for (int i = 0; i < outbox.n; i++) {
        Out *o = outbox.v[i];
        if (o->temp != temp || o->undone) continue;
        o->undone = o->failed = true;
        set_str(&o->error, tr("You took this letter back, and Fosta closed right after that. It was not sent."));
        undone_once(); // o may be gone
        keep(KEEP_OUTBOX);
        touch(CH_OUTBOX);
        return;
    }
}
bool model_undone(int temp) {
    for (int i = 0; i < outbox.n; i++) if (outbox.v[i]->temp == temp) return outbox.v[i]->undone;
    return false;
}
void model_outgoing(int account, int temp, const Draft *d, i64 made, i64 when, const char *answers, const char *forwards) {
    Posted p;
    if (posted_get(d->letter, &p) && p.rev != d->rev) return; // it was taken back, and that waits behind it in the queue. Shown it would seem to go
    for (int i = 0; i < outbox.n; i++) {
        if (outbox.v[i]->temp != temp) continue;
        if (!outbox.v[i]->undone) return;
        Op *op = op_new(OP_UNSEND, account); // taken back, and the order had not reached the engine's queue yet
        op->temp = temp;
        posted_not(outbox.v[i], op); // with the note, which is not there either: by that the letter finds its files again (569)
        return;
    }
    Out *o = xcalloc(1, sizeof *o);
    draft_copy(&o->d, d);
    o->d.account = account;
    o->d.reply_to_email = o->d.forward_email = o->d.draft_email = 0; // numbers of another run
    for (int i = 0; i < o->d.files.n; i++) o->d.files.v[i].progress = 1;
    o->id = temp_next(); o->temp = temp;
    o->made = made; o->when = when ? when : made;
    Buf to = {0};
    addrs_format(d->to.n ? &d->to : d->cc.n ? &d->cc : &d->bcc, true, &to);
    o->to = to.p ? to.p : xstrdup("");
    o->answers = dup(answers); o->forwards = dup(forwards);
    o->answers_in = o->forwards_in = account;
    o->old = true;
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
void model_sent(int temp, Sent how, const char *error) {
    Out *o = NULL;
    for (int i = 0; i < outbox.n; i++) if (outbox.v[i]->temp == temp) o = outbox.v[i];
    if (!o) return;
    if (how != SENT_YES) {
        o->failed = true;
        o->arrived = false; // what lay in Sent goes again, or was not this one
        // Refused now, and an earlier try of it may have arrived (finished is the number of that one): that stays as unknown as before, whatever this one says
        const bool before = how == SENT_NO && o->finished;
        o->doubt = how == SENT_DOUBT || o->filed || before;
        if (how == SENT_DOUBT && o->finished != temp && !o->filed) finished_gone(o), o->finished = temp;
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
        if (error && *error) account_say(account_of(o->d.account), error); // sent, but not to everybody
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
void outbox_flush(void) { // before leaving
    for (int i = 0; i < opened.n; i++) if (opened.v[i]->dirty) open_send(opened.v[i]);
}
static void import_free_all(void);
void drafts_reset(void) {
    import_free_all();
    while (opened.n) open_drop(opened.v[0]);
    while (outbox.n) out_drop(outbox.v[0]);
    vec_free(&leaving); vec_free(&known_own);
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
    jw_kint(w, "id", o->id); jw_kint(w, "temp", o->temp); jw_kint(w, "when", o->when); jw_kint(w, "made", o->made); jw_kstr(w, "toText", o->to);
    if (o->error) jw_kstr(w, "error", o->error);
    if (o->doubt) jw_kbool(w, "doubt", true);
    if (o->filed) jw_kbool(w, "filed", true);
    if (o->begun) jw_kbool(w, "begun", true);
    if (o->partly) jw_kbool(w, "partly", true);
    if (o->as) jw_kstr(w, "as", o->as);
    if (o->finished) jw_kint(w, "finished", o->finished);
    jw_kint(w, "draft", o->d.id);
    link_json(w, "answers", "answersIn", o->d.reply_to_email, o->answers, o->answers_in);
    link_json(w, "forwards", "forwardsIn", o->d.forward_email, o->forwards, o->forwards_in);
    draft_put(w, &o->d, false);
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
void outbox_load(const Json *j) {
    // Beyond the last one kept, and beyond all that the engine has found on the disk (model_temp_used): a run that was killed
    // gave out more of them than it could write here. None may name a second thing
    enum { GAP = 100000 };
    temp_last = MAX(temp_last, (int)CLAMP(json_int(j, "next", 0) + GAP, 0, 0x7FFFFFF0));
    for (const Json *b = json_get(j, "outbox") ? json_get(j, "outbox")->child : NULL; b; b = b->next) model_temp_used((int)json_int(b, "id", 0)), model_temp_used((int)json_int(b, "temp", 0));
    for (const Json *b = json_get(j, "outbox") ? json_get(j, "outbox")->child : NULL; b; b = b->next) {
        Out *o = xcalloc(1, sizeof *o);
        if (out_find((int)json_int(b, "id", 0))) { free(o); continue; }
        o->id = (int)json_int(b, "id", 0); o->temp = (int)json_int(b, "temp", 0); o->when = json_int(b, "when", 0); o->made = json_int(b, "made", o->when);
        o->to = xstrdup(json_str(b, "toText"));
        o->error = dup_key(b, "error");
        o->undone = json_bool(b, "undone", false);
        if (o->undone && !o->error) set_str(&o->error, tr("You took this letter back, and Fosta closed right after that. It was not sent."));
        o->failed = o->error != NULL;
        o->doubt = json_bool(b, "doubt", false);
        o->filed = json_bool(b, "filed", false);
        o->begun = json_bool(b, "begun", false);
        o->partly = json_bool(b, "partly", false);
        o->as = dup_key(b, "as");
        o->finished = (int)json_int(b, "finished", 0);
        Draft *d = &o->d;
        draft_take(b, d);
        d->id = (int)json_int(b, "draft", 0);
        for (int i = 0; i < d->files.n; i++) d->files.v[i].progress = 1;
        o->answers = dup_key(b, "answers"); o->forwards = dup_key(b, "forwards");
        o->answers_in = (int)json_int(b, "answersIn", d->account); o->forwards_in = (int)json_int(b, "forwardsIn", d->account); // their emails are not loaded yet
        o->old = true;
        vec_push(&outbox, o);
    }
    undone_once();
    if (outbox.n && !m.demo) disk_soon(); // likewise
}
static bool lies_in_sent(const Out *o) { // the server's copy of it
    for (int i = m.n_em - 1; i > 0; i--) {
        const Email *e = email_get(i);
        if (e && e->account == o->d.account && !email_local(e) && !(e->flags & F_DRAFT) && email_in_role(e, ROLE_SENT) && e->date >= o->made - 300 && str_eq(e->subject ? e->subject : "", o->d.subject ? o->d.subject : "") &&
            e->to.n == o->d.to.n && (!e->to.n || str_ieq(e->to.v[0].email, o->d.to.v[0].email))) return true;
    }
    return false;
}
// Letters of an earlier run that wait, and the engine has neither an order for them nor news. Those that lie in Sent went out while that run was ending.
// Of all others the order was lost, as by a power cut (578, 582): nobody says that such a letter has gone, it stays and the person is asked
void outbox_check(void) {
    for (int i = 0; i < outbox.n && !m.demo; i++) { // of an earlier run, as soon as its account and what it answers are here
        Out *o = outbox.v[i];
        if (o->partly) { out_show(o); continue; }
        if (!o->shown && box_role(o->d.account, ROLE_SENT)) out_show(o);
        else if (o->shown && !o->linked && (!o->filed || email_live(o->shown)) && email_find(o->answers_in, o->answers)) { out_unshow(o); out_show(o); }
    }
    if (m.demo || engine_pending()) return;
    for (int i = outbox.n; i-- > 0;) {
        Out *o = outbox.v[i];
        Account *a = account_of(o->d.account);
        if (o->partly && o->failed && o->there && !model_find(o->d.account, o->as) && a && a->state == ACC_OK && a->sync >= 1) { out_forget(o); continue; } // the person has deleted the letter from Sent: that is an answer, too
        if (o->filed && o->old && a && a->state == ACC_OK && a->sync >= 1) { o->old = false; out_push(o); continue; } // the order was lost; done twice it does no harm
        if (o->old && !o->failed && !o->filed && a && a->state == ACC_OK && a->sync >= 1 && o->when + 45 < clock_now())
            lies_in_sent(o) ? model_sent(o->temp, SENT_YES, NULL)
                            : model_sent(o->temp, SENT_DOUBT, tr("Fosta closed while this letter was waiting, and cannot tell whether it arrived. Ask the recipient before you send it again."));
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
    if (e->text) escape(out, e->text, true);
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
    if (e->text) buf_str(out, e->text);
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
static char *prefixed(const char *prefix, const char *subject) {
    const char *base = subject_base(subject);
    Buf b = {0};
    buf_fmt(&b, "%s%s", prefix, base);
    return str_line(b.p);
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
    bool mine = out->account == e->account ? m.hot[id].bits & H_MINE : e->from.n && me_in_account(out->account, e->from.v[0].email); // what the owner of the mailbox wrote is not ours
    const Addrs *first = mine ? &e->to : e->reply_to.n ? &e->reply_to : &e->from;
    for (int i = 0; i < first->n; i++) if (!addrs_have(&out->to, first->v[i].email)) addr_push(&out->to, first->v[i].name, first->v[i].email);
    const Addrs *more[] = {&e->to, &e->cc};
    for (int k = mine ? 1 : 0; all && k < 2; k++)
        for (int i = 0; i < more[k]->n; i++) {
            const Addr *a = &more[k]->v[i];
            if (!me_in_account(out->account, a->email) && !addrs_have(&out->to, a->email) && !addrs_have(&out->cc, a->email)) addr_push(&out->cc, a->name, a->email);
        }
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
    for (int i = 0; i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        OutFile n = {.name = dup(f->name), .type = dup(f->type), .cid = dup(f->cid), .blob = dup(f->blob), .size = f->size, .progress = 1, .blob_in = e->account};
        vec_push(&out->files, n);
    }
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
// A file of many letters is taken in slices, so that the window goes on living meanwhile
typedef struct { Map f; const char *at; int box, n, deed; bool mbox; Dict ids; } Import; // ids: the letters here by their Message-ID
static Vec(Import *) imports;
static Ints importing; // the account of every letter that is on its way there
int account_waiting(int id) {
    int n = m.demo ? 0 : engine_account_pending(id);
    for (int i = 0; i < m.accounts.n; i++) {
        const Account *a = m.accounts.v[i];
        if (a->id != id && a->parent != id) continue;
        n += act_held(a->id);
        for (int k = 0; k < importing.n; k++) n += importing.v[k] == a->id;
        for (int k = 0; k < imports.n; k++) n += (box_get(imports.v[k]->box) ? box_get(imports.v[k]->box)->account : 0) == a->id; // the rest of a large file
    }
    return n;
}
static void importing_less(int account) { for (int i = importing.n; i-- > 0;) if (importing.v[i] == account) { importing.v[i] = importing.v[--importing.n]; break; } }

// What an import brought, so that it can be taken back: exactly these letters go to the trash. The id of a letter is not for
// ever: Stalwart gives a new one to those of a conversation that is joined with another, and a file full of letters does just
// that. Its Message-ID and its size tell who it is then, but only where the new id comes in the very moment in which the old one
// goes: the same letter may come from somewhere else at any other time. When in doubt an imported letter stays in the inbox, and
// no other one goes to the trash: one without a Message-ID is known by its id alone, and one that the server did not take is not looked for
typedef enum { ON_ITS_WAY, HERE, FAILED, CALLED_OFF } Came;
typedef struct { Came came; int deed, account, box, next; bool known_as, seen, gone; u64 key; char *jid; double told; } Brought; // next: another one with this key, 0: none. known_as: it has a Message-ID. seen: the letter with this id was here, gone: and is not there any more. told: when the server gave the id
static Vec(Brought) brought;
static int brought_base;       // those of an earlier run of the model: their answers may still come
typedef struct { bool done, off, cut; } ImportDeed;
static Vec(ImportDeed) deeds;       // each mail_import is one, its number is the place here and 1; done: once; off: taken back; cut: some of it never went up
static int letters_brought;
static Dict brought_by;        // key: the place in brought and 1
typedef struct { int email; double at; } Arrived;
static struct { int timer; Vec(Arrived) v; } arrived; // letters that say they are one of these, under an id that we do not know
enum { AT_ONCE = 6, SOON = 120 }; // seconds. The old id is told right after the new one; and an id that never showed itself is given up after some minutes
static u64 letter_key(int account, const char *mid, size_t n, u64 size) { return hash_bytes(&(u64[]){(u64)account, size}, 16, hash_bytes(mid ? mid : "", mid ? n : 0, 5)) | 1; }
static u64 email_key(const Email *e) { return letter_key(e->account, e->message_id, e->message_id ? strlen(e->message_id) : 0, (u64)e->size); }
static u64 source_key(int account, const char *p, size_t n, bool *has_name) {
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
    *has_name = len > 0;
    return letter_key(account, len ? mid : NULL, len, n);
}
static int brought_new(const Mailbox *b, int deed, const char *p, size_t n, const char *jid) {
    Brought x = {.came = jid ? HERE : ON_ITS_WAY, .deed = deed, .account = b->account, .box = b->id, .jid = jid ? xstrdup(jid) : NULL, .seen = jid};
    x.key = source_key(b->account, p, n, &x.known_as);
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
    deeds.v[stopping - 1].cut = true;
    importing_less(brought.v[i - 1].account);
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

static void imported(const char *jid, const char *err, void *user) {
    int i = (int)(intptr_t)user - brought_base;
    if (i < 1 || i > brought.n) return; // asked before everything began anew
    Brought *x = &brought.v[i - 1];
    importing_less(x->account);
    const bool off = deeds.v[x->deed - 1].off;
    x->came = !jid ? FAILED : *jid ? HERE : CALLED_OFF; // CALLED_OFF: it was there before, and is not ours to take away
    if (jid && *jid) {
        set_str(&x->jid, jid);
        x->told = now_s(), x->seen = email_find(x->account, jid);
        const Mailbox *trash = off ? trash_of(x->account) : NULL;
        if (trash) letter_there(x, true, trash);
    }
    if (jid || off) return;
    Account *a = account_of(x->account);
    char t[768];
    if (err && *err) snprintf(t, sizeof t, tr("A letter could not be imported: %s"), err);
    else snprintf(t, sizeof t, "%s", tr("A letter could not be imported. The server refused it."));
    account_say(a, t);
}
static bool import_one(const char *p, size_t n, Mailbox *b, Dict *ids, int deed) {
    while (n && (*p == '\r' || *p == '\n')) p++, n--;
    if (n < 16 || !memchr(p, ':', n)) return false;
    if (!m.demo) { vec_push(&importing, b->account); engine_import(b->account, p, n, b->jid, imported, (void *)(intptr_t)(brought_base + brought_new(b, deed, p, n, NULL))); return true; }
    Mime *mime = mime_parse(p, n);
    if (!mime) return false;
    char jid[40];
    snprintf(jid, sizeof jid, "demo-import-%d", temp_next());
    // What it answers may be here already
    char *re = mime->headers ? mime_header(mime->headers, "In-Reply-To", false) : NULL;
    Email *e = email_new(b->account, jid, NULL);
    for (char *save, *id = re ? strtok_r(re, "<> \t\r\n", &save) : NULL; id; id = strtok_r(NULL, "<> \t\r\n", &save)) {
        const Email *to = email_get(dict_get(ids, jid_hash(0, id)));
        if (to && str_eq(to->message_id, id)) { email_thread(e, to->thread); break; }
    }
    free(re);
    mime_to_email(mime, e);
    if (!e->date) e->date = e->sent ? e->sent : clock_now();
    e->size = n;
    e->body = BODY_READY;
    e->flags |= F_SEEN;
    vec_push(&e->boxes, b->id);
    demo_import(e, mime);
    demo_keep_source(e, p, n);
    model_email_ready(e, false);
    brought_new(b, deed, p, n, jid);
    if (e->message_id) dict_set(ids, jid_hash(0, e->message_id), e->id);
    mime_free(mime);
    return true;
}
static void import_free(Import *x) {
    for (int i = 0; i < imports.n; i++) if (imports.v[i] == x) { vec_del(&imports, i); break; }
    unmap(x->f);
    dict_free(&x->ids);
    free(x);
}
static void import_letter(Import *x, Mailbox *b) { // from after its "From " line to the next one that follows an empty line
    const char *s = x->at, *end = (const char *)x->f.p + x->f.n, *nl = memchr(s, '\n', (size_t)(end - s));
    const char *z = nl ? nl + 1 : end;
    Buf one = {0};
    bool empty = false;
    while (z < end) {
        const char *e = memchr(z, '\n', (size_t)(end - z));
        const char *next = e ? e + 1 : end;
        if (empty && end - z >= 5 && !memcmp(z, "From ", 5)) break;
        empty = next - z <= 2 && (*z == '\n' || *z == '\r');
        const char *q = z;
        while (q < next && *q == '>') q++;
        if (q > z && next - q >= 5 && !memcmp(q, "From ", 5)) z++; // ">From " was "From "
        buf_add(&one, z, (size_t)(next - z));
        z = next;
    }
    x->n += one.n && import_one(one.p, one.n, b, &x->ids, x->deed);
    buf_free(&one);
    x->at = z;
}
static void import_free_all(void) {
    vec_free(&importing);
    while (imports.n) import_free(imports.v[0]);
    vec_free(&imports);
    brought_base += brought.n;
    for (int i = 0; i < brought.n; i++) free(brought.v[i].jid);
    vec_free(&brought); vec_free(&deeds); vec_free(&arrived.v);
    dict_free(&brought_by);
    if (arrived.timer) loop_cancel(arrived.timer);
    arrived.timer = 0;
}
static bool import_slice(Import *x) { // true: there is more
    Mailbox *b = box_get(x->box);
    const char *end = (const char *)x->f.p + x->f.n;
    for (double until = now_s() + .006; b && x->at < end && (x->n < 20 || now_s() < until);) import_letter(x, b);
    return b && x->at < end;
}
static void import_more(void *user) {
    Import *x = NULL;
    for (int i = 0; i < imports.n; i++) if (imports.v[i] == user) x = imports.v[i];
    if (!x) return; // the model has ended
    if (import_slice(x)) loop_post(import_more, x); else import_free(x);
}
static int letters_left(const Import *x) { // that import_letter will still find; -1: too large to count now
    const char *end = (const char *)x->f.p + x->f.n;
    int n = 1;
    if (end - x->at > 200 << 20) return -1;
    for (const char *s = x->at; (s = memmem(s, (size_t)(end - s), "\nFrom ", 6)); s += 6)
        n += (s > x->at && s[-1] == '\n') || (s > x->at + 1 && s[-1] == '\r' && s[-2] == '\n');
    return n;
}
bool mail_import(const char *path, int box, char err[256]) {
    Mailbox *b = box_get(box);
    letters_brought = 0;
    if (!b) { snprintf(err, 256, "%s", tr("Choose a mailbox to import into.")); return false; }
    Map f = map_file(path);
    if (!f.p) { file_unread(path, err); return false; }
    Import *x = xcalloc(1, sizeof *x);
    *x = (Import){.f = f, .at = (const char *)f.p, .box = box, .deed = deeds.n + 1, .mbox = f.n > 5 && !memcmp(f.p, "From ", 5)};
    for (int i = 1; m.demo && i < m.n_em; i++) if (email_live(i) && m.em[i]->message_id) dict_set(&x->ids, jid_hash(0, m.em[i]->message_id), i);
    bool more = false;
    vec_push(&deeds, ((ImportDeed){0}));
    if (x->mbox) more = import_slice(x); else x->n = import_one(x->at, f.n, b, &x->ids, x->deed);
    bool any = x->n > 0;
    if (!any) snprintf(err, 256, "%s", tr("There is no letter in this file."));
    else {
        const int left = more ? letters_left(x) : 0;
        letters_brought = left < 0 ? -1 : x->n + left;
        act_begin();
        change(K_IMPORT, x->deed, "");
        if (letters_brought < 0) act_end(tr("Imported letters into %s"), box_said(b));
        else if (letters_brought == 1) act_end(tr("Imported 1 letter into %s"), box_said(b));
        else act_end(tr("Imported %d letters into %s"), letters_brought, box_said(b));
    }
    if (more) { vec_push(&imports, x); loop_post(import_more, x); } else import_free(x);
    return any;
}

// Written beside its place, as "Inbox.mbox.part", and called what it is meant to be called once it is whole (410). The place was
// chosen by the person and is not ours, so all of it goes through run_outside
typedef struct { Ints ids; int next; FILE *f; char *path, *part; bool mbox, single, broken; int num, account, whole, why; char err[256]; } Export; // num: what an answer finds it by, as its address may be that of the next one; part: NULL: there is no room beside it; whole: letters written; broken: the file is worth nothing; err: what went wrong, said at the end
static Vec(Export *) exports; // that go on
static int exports_lost, export_last;
int exports_busy(void) { return exports.n; }
int exports_bad(void) { return exports_lost; }
int fsync(int fd); // of unistd.h, whose dup is not ours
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
static void part_close(void *user) { // whole, or gone
    Export *x = user;
    if (!x->f) return;
    bool ok = !x->broken && !fflush(x->f) && !ferror(x->f) && (!x->part || !fsync(fileno(x->f)));
    x->why = errno;
    if (fclose(x->f) && ok) ok = false, x->why = errno; // a full disk may show only here
    x->f = NULL;
    if (ok && x->part && rename(x->part, x->path)) ok = false, x->why = errno;
    if (!ok && x->part) remove(x->part);
    x->broken = !ok;
}
static void export_done(Export *x) {
    const bool file = x->f, said = *x->err;
    if (!x->whole) x->broken = true; // nothing came of it: no empty file. Where only some letters are missing the others are worth keeping, and it is said
    run_outside(part_close, x);
    if (file && x->broken && !said) errno = x->why, file_unwritten(x->err);
    exports_lost += *x->err != 0;
    for (int i = 0; i < exports.n; i++) if (exports.v[i] == x) { vec_del(&exports, i); break; }
    if (*x->err) account_say(account_of(x->account), x->err);
    vec_free(&x->ids); free(x->path); free(x->part); free(x);
}
void exports_stop(void) { // the program ends: what is not whole goes, and answers that still come find nothing
    while (exports.n) {
        Export *x = exports.v[0];
        snprintf(x->err, sizeof x->err, "-");
        x->broken = true, x->account = 0;
        export_done(x);
    }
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
        if (!its) continue;
        snprintf(x->err, sizeof x->err, "-");
        x->broken = true, x->account = 0;
        export_done(x);
    }
}
static void export_got(const void *p, size_t n, const char *err, void *user);
static void export_next(Export *x) {
    while (x->next < x->ids.n && !email_live(x->ids.v[x->next])) x->next++;
    if (x->next >= x->ids.n) { export_done(x); return; }
    mail_source(x->ids.v[x->next], export_got, (void *)(intptr_t)x->num);
}
static void export_got(const void *data, size_t n, const char *err, void *user) {
    Export *x = NULL;
    for (int i = 0; i < exports.n; i++) if (exports.v[i]->num == (int)(intptr_t)user) x = exports.v[i];
    if (!x) return;
    const char *p = data;
    const Email *e = email_get(x->ids.v[x->next++]);
    if (err || !e) {
        log_msg("export: %s", err ? err : "a letter is gone");
        snprintf(x->err, sizeof x->err, "%s", tr("Not every letter could be exported. Try again when the server can be reached."));
    } else if (x->whole++, x->mbox) {
        time_t t = (time_t)e->date;
        struct tm tm;
        char when[64];
        gmtime_r(&t, &tm);
        strftime(when, sizeof when, "%a %b %e %H:%M:%S %Y", &tm);
        fprintf(x->f, "From %s %s\n", e->from.n && !strchr(e->from.v[0].email, ' ') ? e->from.v[0].email : "MAILER-DAEMON", when);
        for (const char *s = p, *end = p + n; s < end;) {
            const char *nl = memchr(s, '\n', (size_t)(end - s)), *q = s;
            size_t len = nl ? (size_t)(nl - s) : (size_t)(end - s);
            while (q < s + len && *q == '>') q++;
            if (s + len - q >= 5 && !memcmp(q, "From ", 5)) fputc('>', x->f);
            fwrite(s, 1, len && s[len - 1] == '\r' ? len - 1 : len, x->f);
            fputc('\n', x->f);
            s += len + 1;
        }
        fputc('\n', x->f);
    } else if (x->single) fwrite(p, 1, n, x->f);
    else {
        char name[1200];
        int k = snprintf(name, sizeof name, "%s/", x->path), start = k;
        for (const char *s = e->subject; *s && k < start + 80; s++) name[k++] = (u8)*s < ' ' || strchr("/\\:*?\"<>|", *s) ? '-' : *s;
        while (k > start && (name[k - 1] & 0xC0) == 0x80) k--; // may have cut a character
        if (k > start && (u8)name[k - 1] >= 0xC0) k--;
        if (k > start && name[start] == '.') name[start] = '-';
        snprintf(name + k, sizeof name - (size_t)k, " %d.eml", e->id);
        if (!write_chosen(name, p, n, 0600)) file_unwritten(x->err);
    }
    if (x->f && ferror(x->f)) x->broken = true, x->next = x->ids.n; // the disk is full: no use going on
    export_next(x);
}
bool mail_export(const int *emails, int n, const char *path, bool mbox, char err[256]) {
    if (n < 1) { snprintf(err, 256, "%s", tr("Choose a letter first.")); return false; }
    Export *x = xcalloc(1, sizeof *x);
    x->mbox = mbox, x->num = ++export_last;
    for (int i = 0; i < n && !x->account; i++) if (email_live(emails[i])) x->account = m.em[emails[i]]->account;
    x->single = !mbox && n == 1;
    x->path = xstrdup(path);
    if (mbox || x->single) run_outside(part_open, x), errno = x->why;
    if (!(x->f || (!mbox && n > 1 && make_dirs_chosen(path)))) {
        file_unwritten(err);
        x->account = 0;
        export_done(x);
        return false;
    }
    for (int i = 0; i < n; i++) vec_push(&x->ids, emails[i]);
    vec_push(&exports, x);
    export_next(x);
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
