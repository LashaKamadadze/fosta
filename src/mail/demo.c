// The demo: a mailbox out of thin air, and an engine that agrees with
// everything after a moment. Nothing here touches disk or network.
#include "mail/parts.h"
#include "mail/demo.h"
#include "mail/jmap_map.h"
#include "draw/image.h"
#include "pim/pim.h"
#include <math.h>
#include <pthread.h>
#include <time.h>

// ── The engine that is not there ────────────────────────────────
typedef struct { Op *op; int timer; double due; } Pending; // due: it has no timer of its own, soon_done comes for it
static Vec(Pending *) pending;
static int serial, answers, soon_timer;

static void pending_drop(Pending *p) {
    for (int i = 0; i < pending.n; i++) if (pending.v[i] == p) { vec_del(&pending, i); break; }
    if (p->timer) loop_cancel(p->timer);
    op_free(p->op);
    free(p);
}
static void answer_comes(void *user) { // writing to Nino gets an answer, once
    int to = (int)(intptr_t)user;
    Email *sent = email_get(to);
    if (!m.demo || !sent) return;
    char jid[32];
    snprintf(jid, sizeof jid, "demo-new-%d", ++serial);
    Email *e = email_new(sent->account, jid, NULL);
    email_thread(e, sent->thread);
    addr_push(&e->from, "Nino Beridze", "nino.beridze@post.example");
    addrs_copy(&e->to, &sent->from);
    Buf s = {0};
    buf_fmt(&s, "Re: %s", subject_base(sent->subject));
    e->subject = s.p;
    e->text = xstrdup("You answer faster than the kettle boils!\n\nReading it now, with tea. Real answer tonight, I promise.\n\nN.\n");
    e->preview = xstrdup("You answer faster than the kettle boils! Reading it now, with tea. Real answer tonight, I promise.");
    e->date = e->sent = clock_now();
    e->size = 1900;
    e->body = BODY_READY;
    e->spf = e->dkim = e->dmarc = 1;
    Mailbox *in = box_role(sent->account, ROLE_INBOX);
    if (in) vec_push(&e->boxes, in->id);
    demo_head(e, NULL);
    model_email_ready(e, true);
}
static const char *source_id(const Email *e) {
    static char id[80];
    snprintf(id, sizeof id, "source-%.64s", e->jid);
    return id;
}
void demo_keep_source(const Email *e, const char *p, size_t n) { demo_blob_put(source_id(e), p, n); }
// sealed: the finished message of a signed or encrypted letter; then Sent shows that, not the draft
Email *demo_deliver(const Draft *d, const char *finished) {
    char jid[32];
    Piece one;
    char *sealed = part_at(finished, 0, &one) ? xstrndup(one.msg, one.n) : NULL; // the others are for those in Bcc
    snprintf(jid, sizeof jid, "demo-sent-%d", ++serial);
    Email *e = email_new(d->account, jid, NULL), *re = email_get(d->reply_to_email ? d->reply_to_email : d->forward_email);
    if (re) email_thread(e, re->thread);
    Mime *mime = sealed ? mime_parse(sealed, strlen(sealed)) : NULL;
    if (mime) {
        mime_to_email(mime, e);
        e->date = e->sent = clock_now();
        e->size = strlen(sealed);
        e->body = BODY_READY;
        e->flags |= F_SEEN;
        demo_import(e, mime);
        demo_keep_source(e, sealed, strlen(sealed));
        mime_free(mime);
    } else draft_to_email(d, e);
    vec_push(&e->boxes, box_for_role(d->account, ROLE_SENT));
    if (!mime) demo_head(e, NULL);
    model_email_ready(e, false);
    free(sealed);
    for (int i = 0; i < d->to.n; i++)
        if (str_ieq(d->to.v[i].email, "nino.beridze@post.example") && !answers++) loop_timer(8, answer_comes, (void *)(intptr_t)e->id);
    return e;
}
static void sent(Pending *p) {
    demo_deliver(p->op->draft, p->op->json);
    model_sent(p->op->temp, true, NULL);
    pending_drop(p);
    touch(CH_ACCOUNTS);
}
static void original_here(const void *data, size_t n, const char *err, void *user) { // the letter that is forwarded as a file
    Pending *p = user;
    Draft *d = p->op->draft;
    const Email *e = email_get(d->forward_email);
    if (err || !e) {
        model_sent(p->op->temp, false, tr("The letter you are forwarding is no longer on the server."));
        pending_drop(p);
        return;
    }
    char id[48];
    snprintf(id, sizeof id, "demo-original-%d", ++serial);
    demo_blob_put(id, data, n);
    Buf name = {0};
    buf_fmt(&name, "%s.eml", *e->subject ? e->subject : "message");
    for (char *s = name.p; *s; s++) if (*s == '/' || (u8)*s < ' ') *s = ' ';
    vec_push(&d->files, ((OutFile){.name = name.p, .type = xstrdup("message/rfc822"), .blob = xstrdup(id), .size = n, .progress = 1}));
    sent(p);
}
static void op_done(void *user) {
    Pending *p = user;
    Op *o = p->op;
    char jid[40];
    p->timer = 0;
    if (o->type == OP_FILED) { sent(p); return; }
    if (o->type == OP_SEND) {
        const Email *whole = o->draft->as_attachment && !o->json ? email_get(o->draft->forward_email) : NULL;
        if (whole) demo_source(whole, original_here, p); // p waits for it
        else if (o->draft->as_attachment && !o->json) original_here(NULL, 0, NULL, p);
        else sent(p);
        return;
    }
    snprintf(jid, sizeof jid, "demo-made-%d", ++serial);
    if (o->type == OP_BOX_NEW) model_box_made(o->temp, jid);
    else if (o->type == OP_PUT && o->temp) model_put_made(o->kind, o->temp, jid);
    else if (o->type == OP_DRAFT) model_put_made("Draft", o->temp, jid);
    pending_drop(p);
    touch(CH_ACCOUNTS); // how much is waiting
}
static void soon_done(void *user) { // one timer for all of them, and a slice of time: an address book brings 20 000 at once
    (void)user;
    const double now = now_s();
    double next = 0;
    for (int i = 0; i < pending.n && !next;) {
        Pending *p = pending.v[i];
        if (!p->due) i++;
        else if (p->due > now || now_s() > now + 0.004) next = MAX(p->due, now);
        else op_done(p); // which takes it out
    }
    soon_timer = next ? loop_timer(next - now, soon_done, NULL) : 0;
}
void demo_push(Op *o) {
    double wait = 0.3;
    if (o->type == OP_UNSEND) {
        for (int i = 0; i < pending.n; i++) if (pending.v[i]->op->type == OP_SEND && pending.v[i]->op->temp == o->temp) { pending_drop(pending.v[i]); break; }
    } else if (o->type == OP_SEND) wait = MAX((double)(o->draft->send_at - clock_now()), 0) + 0.8;
    Pending *p = xcalloc(1, sizeof *p);
    p->op = o;
    vec_push(&pending, p);
    if (o->type == OP_SEND) { p->timer = loop_timer(wait, op_done, p); return; }
    p->due = now_s() + wait;
    if (!soon_timer) soon_timer = loop_timer(wait, soon_done, NULL);
}
int demo_pending(void) {
    int n = 0;
    for (int i = 0; i < pending.n; i++) n += pending.v[i]->op->type != OP_SEND || pending.v[i]->op->draft->send_at <= clock_now();
    return n;
}

// ── Attachments: made when somebody looks ───────────────────────
typedef struct { char *id; MakeFn make; int arg; Buf data, begin; bool slow, making; } Blob; // slow: painted on a thread of its own
static Vec(Blob *) blobs;
static Dict blob_at; // place in blobs, counted from 1
static Blob *blob_of(const char *id) { int i = id ? dict_get(&blob_at, jid_hash(0, id)) : 0; return i ? blobs.v[i - 1] : NULL; }
static Blob *blob_new(const char *id) {
    Blob *b = blob_of(id);
    if (b) { buf_free(&b->data); buf_free(&b->begin); b->slow = b->making = false; return b; }
    b = xcalloc(1, sizeof *b);
    b->id = xstrdup(id);
    vec_push(&blobs, b);
    dict_set(&blob_at, jid_hash(0, id), blobs.n);
    return b;
}
void demo_blob_add(const char *id, MakeFn fn, int arg) { Blob *b = blob_new(id); b->make = fn; b->arg = arg; }
void demo_blob_paint(const char *id, MakeFn fn, int arg) { demo_blob_add(id, fn, arg); blob_of(id)->slow = true; }
void demo_blob_put(const char *id, const void *p, size_t n) { buf_add(&blob_new(id)->data, p, n); }
void demo_blob_sized(const char *id, int w, int h) {
    u8 p[33] = "\x89PNG\r\n\x1a\n\0\0\0\rIHDR";
    for (int i = 0; i < 4; i++) p[16 + i] = (u8)(w >> (24 - 8 * i)), p[20 + i] = (u8)(h >> (24 - 8 * i));
    p[24] = 8, p[25] = 2;
    buf_add(&blob_of(id)->begin, p, sizeof p);
}
bool demo_blob_begin(const char *id, const void **p, size_t *n) {
    const Blob *b = blob_of(id);
    const Buf *d = !b ? NULL : b->data.n ? &b->data : &b->begin;
    if (!d || !d->n) return false;
    *p = d->p, *n = d->n;
    return true;
}
const Buf *demo_data(const char *id) {
    Blob *b = blob_of(id);
    if (!b) return NULL;
    if (!b->data.n && b->make) b->make(b->arg, &b->data);
    return &b->data;
}
typedef struct { char *blob; int email; BlobFn fn; void *user; const char *err; int timer; bool waiting; } Give; // answers come later, as from a server
static Vec(Give *) gives;
static void give(void *user);

// A picture takes 100 ms to paint: the interface goes on meanwhile
typedef struct { char *id; MakeFn make; int arg, filling; Buf out; } Paint;
static int filling; // counts how often the demo was filled: a picture for an earlier one comes too late
static void painted(void *user) {
    Paint *p = user;
    Blob *b = p->filling == filling ? blob_of(p->id) : NULL;
    if (b && b->making) {
        b->slow = b->making = false;
        if (!b->data.n) { b->data = p->out; p->out = (Buf){0}; }
    }
    for (int i = 0; i < gives.n; i++) if (gives.v[i]->waiting) { gives.v[i]->waiting = false; gives.v[i]->timer = loop_timer(0, give, gives.v[i]); }
    buf_free(&p->out);
    free(p->id); free(p);
}
static void *paint_run(void *user) { Paint *p = user; p->make(p->arg, &p->out); loop_post(painted, p); return NULL; }
static bool paint(Blob *b) { // false: there is no thread for it, so it is made here
    if (b->making) return true;
    Paint *p = xcalloc(1, sizeof *p);
    *p = (Paint){.id = xstrdup(b->id), .make = b->make, .arg = b->arg, .filling = filling};
    pthread_t t;
    b->making = !pthread_create(&t, NULL, paint_run, p);
    if (b->making) { pthread_detach(t); return true; }
    b->slow = false;
    free(p->id); free(p);
    return false;
}
static Blob *unpainted(const Give *g) { // the first picture that this answer still waits for
    const Email *e = email_get(g->email);
    if (e && blob_of(source_id(e))) return NULL;
    for (int i = 0; i < (e ? e->files.n : 1); i++) {
        Blob *b = blob_of(e ? e->files.v[i].blob : g->blob);
        if (b && b->slow && !b->data.n) return b;
    }
    return NULL;
}
static void give(void *user) {
    Give *g = user;
    if (!m.ready) { g->timer = loop_timer(1, give, g); return; } // the demo is over, and nothing has come after it
    g->timer = 0;
    for (Blob *b; !g->err && (b = unpainted(g));) if (paint(b)) { g->waiting = true; return; }
    Buf source = {0};
    const Email *e = email_get(g->email);
    if (e) demo_source_write(e, &source);
    else if (g->email) g->err = tr("This letter is gone.");
    for (int i = 0; i < gives.n; i++) if (gives.v[i] == g) { vec_del(&gives, i); break; }
    const Buf *b = g->blob ? demo_data(g->blob) : &source;
    if (g->err || !b) g->fn(NULL, 0, g->err ? g->err : tr("This attachment is not in the demo."), g->user);
    else g->fn(b->p ? b->p : "", b->n, NULL, g->user);
    buf_free(&source);
    free(g->blob);
    free(g);
}
static Give *give_soon(double wait, BlobFn fn, void *user) {
    Give *g = xcalloc(1, sizeof *g);
    g->fn = fn; g->user = user;
    vec_push(&gives, g);
    g->timer = loop_timer(wait, give, g);
    return g;
}
void demo_blob(const char *blob, BlobFn fn, void *user) { give_soon(0.05, fn, user)->blob = xstrdup(blob); }
void demo_source(const Email *e, BlobFn fn, void *user) { give_soon(0.05, fn, user)->email = e->id; }
void demo_remote(const char *url, BlobFn fn, void *user) { // the pictures that some letters ask for
    Give *g = give_soon(0.4, fn, user);
    int which = str_ifind(url, "/kazbegi") ? 0 : str_ifind(url, "/balconies") ? 1 : str_ifind(url, "/coast") ? 2 : str_ifind(url, "/poster") ? 4 : -1;
    char id[32];
    snprintf(id, sizeof id, "remote-%d", which);
    if (which >= 0 && !blob_of(id)) demo_blob_paint(id, art_photo, which);
    if (which >= 0) g->blob = xstrdup(id);
    else g->err = tr("The demo stays offline.");
}

typedef struct { void (*fn)(const char *, const char *, float, void *); void *user; char id[32]; int step; } Up;
static Vec(Up *) ups;
static void up_step(void *user) {
    Up *u = user;
    if (++u->step < 6) { loop_timer(0.08, up_step, u); u->fn(NULL, NULL, (float)u->step / 6, u->user); return; }
    for (int i = 0; i < ups.n; i++) if (ups.v[i] == u) { vec_del(&ups, i); break; }
    u->fn(u->id, NULL, 1, u->user);
    free(u);
}
void demo_upload(const void *p, size_t n, void (*fn)(const char *blob, const char *err, float progress, void *user), void *user) {
    Up *u = xcalloc(1, sizeof *u);
    u->fn = fn; u->user = user;
    snprintf(u->id, sizeof u->id, "demo-up-%d", ++serial);
    demo_blob_put(u->id, p, n);
    vec_push(&ups, u);
    loop_timer(0.08, up_step, u);
}
static bool sealed_in(const Mime *p, int depth) {
    for (; p && depth < 20; p = p->next)
        if (part_sealed(p->type, p->name) || (str_starts(p->type, "multipart/") && sealed_in(p->child, depth + 1))) return true;
    return false;
}
void demo_import(Email *e, const Mime *mime) { // its parts become blobs of their own
    if (!str_starts(mime->type, "multipart/")) e->flags |= e->flags & F_SIGNED && str_ifind(mime->type, "pkcs7-mime") ? F_OPAQUE : 0;
    else if (!(e->flags & F_ENCRYPTED) && sealed_in(mime->child, 0)) e->flags |= e->flags & F_SIGNED ? F_ENCRYPTED : F_INSIDE;
    for (int i = 0; i < e->files.n; i++) {
        Attachment *f = &e->files.v[i];
        const Mime *part = f->blob && str_starts(f->blob, "part:") ? mime_part(mime, atoi(f->blob + 5)) : NULL;
        if (!part) continue;
        char id[48];
        snprintf(id, sizeof id, "%s-%d", e->jid, i);
        demo_blob_put(id, part->body.p ? part->body.p : "", part->body.n);
        set_str(&f->blob, id);
    }
}
void demo_reset(void) {
    while (pending.n) pending_drop(pending.v[pending.n - 1]);
    if (soon_timer) loop_cancel(soon_timer);
    soon_timer = 0;
    for (int i = 0; i < blobs.n; i++) { free(blobs.v[i]->id); buf_free(&blobs.v[i]->data); buf_free(&blobs.v[i]->begin); free(blobs.v[i]); }
    // Who still waits for an answer hears that there is none as soon as other mail is here (setup ends the demo). At the end of the program
    // there is none: nobody is called, and nothing is lost (413)
    for (int i = 0; i < gives.n; i++) {
        Give *g = gives.v[i];
        if (g->timer) loop_cancel(g->timer);
        free(g->blob);
        g->blob = NULL, g->email = 0, g->waiting = false;
        g->err = tr("This letter is gone.");
        g->timer = loop_timer(0, give, g);
    }
    dict_free(&blob_at); vec_free(&pending); vec_free(&blobs); vec_free(&gives);
    serial = answers = 0;
    filling++;
}

// ── Letters as they would travel ────────────────────────────────
static void base64(const void *data, size_t n, int width, Buf *out) {
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const u8 *p = data;
    int col = 0;
    for (size_t i = 0; i < n; i += 3) {
        u32 v = (u32)p[i] << 16 | (i + 1 < n ? (u32)p[i + 1] << 8 : 0) | (i + 2 < n ? p[i + 2] : 0);
        char q[4] = {A[v >> 18], A[v >> 12 & 63], i + 1 < n ? A[v >> 6 & 63] : '=', i + 2 < n ? A[v & 63] : '='};
        buf_add(out, q, 4);
        if (width && (col += 4) >= width) { buf_str(out, "\r\n"); col = 0; }
    }
    if (width && col) buf_str(out, "\r\n");
}
static void head_text(Buf *b, const char *s) { // RFC 2047 where it must be
    bool plain = true;
    for (const char *c = s; s && *c; c++) plain &= (u8)*c < 0x80 && (u8)*c >= ' ';
    if (plain) { buf_str(b, s); return; }
    for (int first = 1; *s; first = 0) {
        size_t n = strlen(s);
        if (n > 42) { n = 42; while (((u8)s[n] & 0xC0) == 0x80) n--; }
        buf_str(b, first ? "=?utf-8?B?" : "\r\n =?utf-8?B?");
        base64(s, n, 0, b);
        buf_str(b, "?=");
        s += n;
    }
}
static void head_addrs(Buf *b, const char *name, const Addrs *a) {
    if (!a->n) return;
    buf_fmt(b, "%s: ", name);
    for (int i = 0; i < a->n; i++) {
        if (i) buf_str(b, ",\r\n ");
        if (!a->v[i].name) { buf_str(b, a->v[i].email); continue; }
        bool quote = strpbrk(a->v[i].name, "()<>[]:;@\\,.\"") != NULL;
        if (quote) buf_ch(b, '"');
        head_text(b, a->v[i].name);
        if (quote) buf_ch(b, '"');
        buf_fmt(b, " <%s>", a->v[i].email);
    }
    buf_str(b, "\r\n");
}
static void head_ids(Buf *b, const char *name, const char *ids) { // kept bare, with spaces between
    if (!ids || !*ids) return;
    buf_fmt(b, "%s:", name);
    for (const char *s = ids; *s;) {
        size_t n = strcspn(s, " ");
        if (n) buf_fmt(b, "%s<%.*s>", s == ids ? " " : "\r\n ", (int)n, s);
        s += n;
        s += *s == ' ';
    }
    buf_str(b, "\r\n");
}
static void date_header(i64 t, char out[64]) {
    static const char *const D[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const M[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_t tt = (time_t)t;
    struct tm tm;
    localtime_r(&tt, &tm);
    long off = tm.tm_gmtoff / 60;
    snprintf(out, 64, "%s, %d %s %d %02d:%02d:%02d %c%02ld%02ld", D[tm.tm_wday], tm.tm_mday, M[tm.tm_mon], tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec,
             off < 0 ? '-' : '+', labs(off) / 60, labs(off) % 60);
}
void demo_head(Email *e, const char *extra) {
    Buf b = {0};
    char when[64];
    const char *from = e->from.n ? e->from.v[0].email : "", *host = strrchr(from, '@');
    host = host ? host + 1 : "post.example";
    if (!e->message_id) {
        Buf id = {0};
        buf_fmt(&id, "%s.%llx@%s", e->jid, (unsigned long long)e->date, host);
        e->message_id = id.p;
    }
    if (!(m.hot[e->id].bits & H_MINE) && e->spf) {
        static const char *const R[] = {"none", "pass", "fail"};
        date_header(e->date, when);
        buf_fmt(&b, "Return-Path: <%s>\r\nReceived: from mx.%s (mx.%s [203.0.113.%d])\r\n\tby in.post.example with ESMTPS id %x; %s\r\n", from, host, host, e->id % 250 + 1, (unsigned)e->id * 2654435u, when);
        buf_fmt(&b, "Authentication-Results: in.post.example; spf=%s smtp.mailfrom=%s;\r\n\tdkim=%s header.d=%s; dmarc=%s\r\n", R[e->spf], from, R[e->dkim], host, R[e->dmarc]);
    }
    date_header(e->sent, when);
    buf_fmt(&b, "Date: %s\r\nMessage-ID: <%s>\r\n", when, e->message_id);
    head_addrs(&b, "From", &e->from);
    head_addrs(&b, "To", &e->to);
    head_addrs(&b, "Cc", &e->cc);
    head_addrs(&b, "Reply-To", &e->reply_to);
    buf_str(&b, "Subject: ");
    head_text(&b, e->subject);
    buf_str(&b, "\r\n");
    head_ids(&b, "In-Reply-To", e->in_reply_to);
    head_ids(&b, "References", e->references);
    if (e->list_id) buf_fmt(&b, "List-Id: <%s>\r\n", e->list_id);
    if (e->list_unsub) buf_fmt(&b, "List-Unsubscribe: %s\r\n", e->list_unsub);
    if (e->list_unsub_post) buf_fmt(&b, "List-Unsubscribe-Post: %s\r\n", e->list_unsub_post);
    if (extra) buf_str(&b, extra);
    buf_str(&b, "MIME-Version: 1.0\r\n");
    bool pictures = false;
    for (int i = 0; i < e->files.n; i++) pictures |= e->files.v[i].inline_;
    if (e->files.n) buf_fmt(&b, "Content-Type: multipart/%s; boundary=\"fosta-demo-%d\"\r\n", pictures ? "related" : "mixed", e->id);
    else if (e->html && e->text) buf_fmt(&b, "Content-Type: multipart/alternative; boundary=\"fosta-demo-%d\"\r\n", e->id);
    else buf_fmt(&b, "Content-Type: text/%s; charset=utf-8\r\nContent-Transfer-Encoding: base64\r\n", e->html ? "html" : "plain");
    free(e->headers);
    e->headers = b.p;
}
void demo_source_write(const Email *e, Buf *out) {
    const char *body[2] = {e->text, e->html}, *type[2] = {"plain", "html"};
    const Buf *kept = demo_data(source_id(e));
    if (kept) { buf_add(out, kept->p, kept->n); return; }
    if (!e->headers) demo_head((Email *)e, NULL);
    buf_str(out, e->headers);
    buf_str(out, "\r\n");
    bool both = e->text && e->html, parts = e->files.n || both;
    if (!parts) { const char *s = e->html ? e->html : e->text ? e->text : ""; base64(s, strlen(s), 76, out); return; }
    if (e->files.n && both) buf_fmt(out, "--fosta-demo-%d\r\nContent-Type: multipart/alternative; boundary=\"fosta-demo-%d-a\"\r\n\r\n", e->id, e->id);
    const char *sub = e->files.n && both ? "-a" : "";
    for (int i = 0; i < 2; i++) {
        if (!body[i]) continue;
        buf_fmt(out, "--fosta-demo-%d%s\r\nContent-Type: text/%s; charset=utf-8\r\nContent-Transfer-Encoding: base64\r\n\r\n", e->id, sub, type[i]);
        base64(body[i], strlen(body[i]), 76, out);
    }
    if (*sub) buf_fmt(out, "--fosta-demo-%d-a--\r\n", e->id);
    for (int i = 0; i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        const Buf *d = demo_data(f->blob);
        buf_fmt(out, "--fosta-demo-%d\r\nContent-Type: %s\r\nContent-Disposition: %s", e->id, f->type ? f->type : "application/octet-stream", f->inline_ ? "inline" : "attachment");
        if (f->name) {
            buf_str(out, "; filename*=utf-8''");
            for (const char *s = f->name; *s; s++)
                if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || strchr("-._", *s)) buf_ch(out, *s); else buf_fmt(out, "%%%02X", (u8)*s);
        }
        if (f->cid) buf_fmt(out, "\r\nContent-ID: <%s>", f->cid);
        bool letter = str_ieq(f->type, "message/rfc822"); // which has to stay as it is, RFC 2046, 5.2.1
        buf_fmt(out, "\r\nContent-Transfer-Encoding: %s\r\n\r\n", letter ? "8bit" : "base64");
        if (d && letter) { buf_add(out, d->p, d->n); buf_str(out, "\r\n"); }
        else if (d) base64(d->p, d->n, 76, out);
    }
    buf_fmt(out, "--fosta-demo-%d--\r\n", e->id);
}
i64 demo_day(int days, int hour, int minute) {
    time_t now = (time_t)clock_now();
    struct tm t;
    localtime_r(&now, &t);
    t.tm_mday += days;
    t.tm_hour = hour; t.tm_min = minute; t.tm_sec = (hour * 7 + minute * 3) % 60;
    t.tm_isdst = -1;
    return (i64)mktime(&t);
}

// ── Accounts, mailboxes, labels ─────────────────────────────────
static int box_make(int account, const char *name, Role role, int parent, int sort) {
    char jid[48];
    snprintf(jid, sizeof jid, "demo-box-%d-%s", account, name);
    Mailbox *b = model_box(account, jid);
    set_str(&b->name, name);
    b->role = role; b->parent = parent; b->sort = sort;
    if (role != ROLE_NONE) b->may_delete = b->may_rename = false;
    return b->id;
}
static void identity(Account *a, const char *id, const char *name, const char *email, const char *signature) {
    vec_push(&a->identities, ((Identity){xstrdup(id), xstrdup(name), xstrdup(email), xstrdup(signature), {0}, {0}}));
}
static void accounts(void) {
    Account *a = model_account(1, "mariam@kobalia.example"), *w = model_account(2, "mariam@kvali.example");
    set_str(&a->name, "Personal");
    set_str(&w->name, "Kvali Studio");
    a->color = 0xFF2C5F93; w->color = 0xFFA94F35;
    for (int i = 0; i < 2; i++) {
        Account *x = i ? w : a;
        x->demo = x->loaded = true; x->state = ACC_OK; x->sync = 1;
        x->can_send_later = x->can_sieve = x->can_vacation = x->can_calendar = x->can_contacts = true;
    }
    a->quota_used = 3435973836; a->quota_total = 10737418240;
    w->quota_used = 9234179686; w->quota_total = 53687091200;
    identity(a, "id-me", "Mariam Kobalia", "mariam@kobalia.example", "<p>Mariam<br><span style=\"color:#777\">Lantern Rise 12, Tbilisi</span></p>");
    identity(a, "id-letters", "Mariam (letterpress)", "press@kobalia.example",
             "<p>Mariam Kobalia<br>Small runs, proper ink<br><a href=\"https://press.kobalia.example\">press.kobalia.example</a></p>");
    identity(w, "id-work", "Mariam Kobalia", "mariam@kvali.example",
             "<p><b>Mariam Kobalia</b><br>Design and engineering, Kvali Studio<br><span style=\"color:#777\">Walnut Row 8, 0105 Tbilisi. <a href=\"https://kvali.example\">kvali.example</a></span></p>");
    static const struct { const char *name; Role role; } R[] = {{"Inbox", ROLE_INBOX}, {"Snoozed", ROLE_SNOOZED}, {"Drafts", ROLE_DRAFTS}, {"Scheduled", ROLE_SCHEDULED},
        {"Sent", ROLE_SENT}, {"Archive", ROLE_ARCHIVE}, {"Spam", ROLE_JUNK}, {"Trash", ROLE_TRASH}};
    for (int acc = 1; acc <= 2; acc++) for (int i = 0; i < COUNT(R); i++) box_make(acc, R[i].name, R[i].role, 0, i);
    int p = box_make(1, "Projects", ROLE_NONE, 0, 1);
    Mailbox *type = box_get(box_make(1, "Mkhedruli revival", ROLE_NONE, p, 1));
    type->favorite = true; type->color = 0xFFC8385A;
    box_make(1, "Letterpress", ROLE_NONE, p, 2);
    box_get(box_make(1, "House", ROLE_NONE, 0, 2))->color = 0xFF5E7A32;
    int t = box_make(1, "Travel", ROLE_NONE, 0, 3);
    box_make(1, "Svaneti by bike", ROLE_NONE, t, 1);
    box_make(1, "Receipts", ROLE_NONE, 0, 4);
    int c = box_make(2, "Clients", ROLE_NONE, 0, 1);
    Mailbox *lyon = box_get(box_make(2, "Musée du Fil", ROLE_NONE, c, 1));
    lyon->favorite = true; lyon->color = 0xFF23806B;
    box_make(2, "Rustavi Works", ROLE_NONE, c, 2);
    box_make(2, "Studio", ROLE_NONE, 0, 2);
    static const struct { const char *name; u32 color; } L[] = {{"Family", 0xFFC8385A}, {"Travel", 0xFF2C5F93}, {"Money", 0xFFB9791F}, {"To read", 0xFF7B4A8E}, {"Waiting for", 0xFF50677F}};
    for (int i = 0; i < COUNT(L); i++) label_create(L[i].name, L[i].color);
    model_changed(CH_ACCOUNTS | CH_BOXES);
}

static int weekday_from(int day, int want) { // the first such weekday on or after a day; 0 Sunday
    time_t t = (time_t)demo_day(day, 12, 0);
    struct tm tm;
    localtime_r(&t, &tm);
    return day + (want - tm.tm_wday + 7) % 7;
}

// ── Contacts ────────────────────────────────────────────────────
// Their portraits are painted beside everything else that is filled in, and hung at the end
enum { FACES = 10 };
static struct { Image *im[FACES]; int of[FACES]; } faces; // of: the contact
static void *faces_paint(void *user) { (void)user; for (int i = 1; i < FACES; i++) faces.im[i] = art_portrait(i); return NULL; }
static void faces_hang(void) {
    for (int i = 1; i < FACES; i++) {
        Contact *c = contact_get(faces.of[i]);
        if (c && !c->photo) c->photo = faces.im[i]; else image_free(faces.im[i]);
        faces.im[i] = NULL;
        faces.of[i] = 0;
    }
}
static int friend(const char *name, const char *email, const char *phone, const char *company, const char *title, int birthday, int face, bool favorite, const char *notes) {
    Contact c = {.account = company && str_eq(company, "Kvali Studio") ? 2 : 1, .jid = "", .name = (char *)name, .company = (char *)(company ? company : ""),
                 .title = (char *)(title ? title : ""), .nickname = "", .notes = (char *)(notes ? notes : ""), .birthday = birthday, .favorite = favorite};
    Field mail[] = {{(char *)(company ? "work" : "home"), (char *)email}}, tel[] = {{"mobile", (char *)phone}};
    c.emails.v = mail; c.emails.n = 1;
    if (phone) { c.phones.v = tel; c.phones.n = 1; }
    change(K_CONTACT, contact_count() + 1, &c);
    if (face) faces.of[face] = contact_count();
    return contact_count();
}
static void contacts(void) {
    time_t t = (time_t)demo_day(weekday_from(6, 5), 12, 0);
    struct tm day;
    localtime_r(&t, &day);
    int nino = friend("Nino Beridze", "nino.beridze@post.example", "+995 555 01 00 14", NULL, "Illustrator", 19910000 + (day.tm_mon + 1) * 100 + day.tm_mday, 1, true, "Allergic to walnuts, which in Georgia is a full-time job.");
    friend("თამარ კობალია", "tamar.kobalia@post.example", "+995 555 01 00 02", NULL, NULL, 19620308, 2, true, "დედა");
    int giorgi = friend("Giorgi Abashidze", "giorgi@abashidze.example", "+995 555 01 00 31", "Abashidze Joinery", "Carpenter", 0, 3, false, "Call, do not write, when it is urgent.");
    int davit = friend("Davit Lomidze", "davit@kvali.example", "+995 555 01 00 47", "Kvali Studio", "Engineer", 19880922, 4, false, NULL);
    int keti = friend("Ketevan Japaridze", "keti@kvali.example", "+995 555 01 00 48", "Kvali Studio", "Director", 1103, 5, true, NULL);
    friend("Jonas Lindqvist", "jonas@lindqvist.example", "+46 70 555 01 22", "Lindqvist Type", "Type designer", 0, 6, false, "Met at the Letters & Tools workshop. Knows everything about ink traps.");
    friend("Amélie Fournier", "amelie.fournier@museedufil.example", "+33 6 55 50 01 87", "Musée du Fil", "Curator", 0, 7, false, NULL);
    friend("Tomasz Wiśniewski", "tomasz@oficyna.example", NULL, "Oficyna Wiśniewski", "Printer", 0, 0, false, NULL);
    int luca = friend("Luca Moretti", "luca.moretti@post.example", "+39 333 555 0119", NULL, NULL, 19900217, 8, false, NULL);
    friend("Олена Шевчук", "olena.shevchuk@post.example", NULL, NULL, "Translator", 0, 0, false, NULL);
    friend("田中 由紀", "yuki@washi-tanaka.example", NULL, "Tanaka Washi", "Papermaker", 0, 0, false, "Answers on Thursdays.");
    friend("Zurab Kobalia", "zurab.kobalia@post.example", "+995 555 01 00 77", NULL, NULL, 19550630, 0, false, "Uncle Zura, Sighnaghi");
    friend("Inês Carvalho", "ines@carvalho.example", "+351 91 555 0143", NULL, "Photographer", 0, 9, false, NULL);
    friend("Priya Raghavan", "priya@letters-tools.example", NULL, "Letters & Tools", "Programme", 0, 0, false, NULL);
    friend("Hannah Weber", "hannah.weber@post.example", "+49 151 5550 0166", NULL, NULL, 1224, 0, false, NULL);
    Contact g = {.account = 1, .jid = "", .name = "Svaneti by bike", .company = "", .title = "", .nickname = "", .notes = "", .is_group = true};
    int in[] = {nino, luca, giorgi};
    g.members.v = in; g.members.n = 3;
    change(K_CONTACT, contact_count() + 1, &g);
    Contact s = {.account = 2, .jid = "", .name = "Studio", .company = "", .title = "", .nickname = "", .notes = "", .is_group = true};
    int team[] = {davit, keti};
    s.members.v = team; s.members.n = 2;
    change(K_CONTACT, contact_count() + 1, &s);
}

// ── Calendars ───────────────────────────────────────────────────
static CalEvent *plan(int cal, const char *title, int day, int h, int mi, int minutes, const char *place, const char *rrule) {
    static int n;
    char jid[32], uid[64];
    snprintf(jid, sizeof jid, "demo-event-%d", ++n);
    snprintf(uid, sizeof uid, "demo-%d@kobalia.example", n);
    CalEvent *e = model_event(cal_get(cal)->account, jid);
    e->calendar = cal;
    set_str(&e->uid, uid); set_str(&e->title, title); set_str(&e->place, place); set_str(&e->rrule, rrule); set_str(&e->zone, "Asia/Tbilisi");
    e->busy = true;
    if (minutes) { e->start = demo_day(day, h, mi) / 60 * 60; e->end = e->start + minutes * 60; }
    else { // a whole day, or h of them
        time_t t = (time_t)demo_day(day, 12, 0);
        struct tm tm;
        localtime_r(&t, &tm);
        tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
        e->all_day = true;
        e->busy = false;
        set_str(&e->zone, NULL);
        e->start = (i64)timegm(&tm);
        e->end = e->start + MAX(h, 1) * 86400;
    }
    return e;
}
static void guest(CalEvent *e, const char *name, const char *email, int status, bool organizer) {
    vec_push(&e->guests, ((Guest){xstrdup(name), xstrdup(email), status, organizer, false}));
}
static void calendars(void) {
    Calendar *me = model_calendar(1, "demo-cal-me"), *work = model_calendar(2, "demo-cal-work");
    set_str(&me->name, "Mariam"); me->color = 0xFF2C5F93; me->is_default = true;
    set_str(&work->name, "Kvali Studio"); work->color = 0xFFA94F35;
    int A = me->id, W = work->id;
    const char *mine = "mariam@kvali.example";
    CalEvent *e = plan(W, "Monday plan", weekday_from(-28, 1), 10, 0, 30, "Kvali, the long table", "FREQ=WEEKLY;BYDAY=MO");
    guest(e, "Ketevan Japaridze", "keti@kvali.example", 1, true); guest(e, "Davit Lomidze", "davit@kvali.example", 1, false); guest(e, "Mariam Kobalia", mine, 1, false);
    e->my_status = 1;
    vec_push(&e->alarms, 10);
    // Next week it is an hour later: an exception
    int next = weekday_from(1, 1);
    CalEvent *x = plan(W, "Monday plan, with breakfast", next, 11, 0, 45, "Kvali, the kitchen", NULL);
    set_str(&x->uid, e->uid);
    x->recurrence = demo_day(next, 10, 0) / 60 * 60;
    x->my_status = 1;
    guest(x, "Ketevan Japaridze", "keti@kvali.example", 1, true); guest(x, "Davit Lomidze", "davit@kvali.example", 1, false); guest(x, "Mariam Kobalia", mine, 1, false);
    e = plan(W, "Desk crit", weekday_from(-30, 4), 16, 0, 60, "Kvali, the wall", "FREQ=WEEKLY;INTERVAL=2;BYDAY=TH");
    guest(e, "Ketevan Japaridze", "keti@kvali.example", 1, true); guest(e, "Mariam Kobalia", mine, 1, false);
    e->my_status = 1;
    plan(A, "Bouldering with Nino", weekday_from(-28, 3), 19, 0, 90, "Boulder hall, Didube", "FREQ=WEEKLY;BYDAY=WE");
    plan(A, "Bread day", weekday_from(-28, 6), 9, 30, 60, "Tone on Asatiani street", "FREQ=WEEKLY;BYDAY=SA");
    plan(A, "Rent", weekday_from(-60, 1), 0, 0, 0, NULL, "FREQ=MONTHLY;BYMONTHDAY=1");
    plan(A, "Water the lemon tree", -9, 0, 0, 0, NULL, "FREQ=DAILY;INTERVAL=3");
    plan(A, "Dentist", workday(-5), 11, 15, 45, "Barnov 41", NULL);
    plan(W, "Museum call: labels, round three", workday(-4), 15, 0, 45, "https://meet.kvali.example/lyon", NULL);
    plan(W, "Proof day at the print shop", -1, 12, 0, 180, "Letterpress room", NULL);
    e = plan(W, "Lyon: loom table walkthrough", 0, 15, 0, 60, "https://meet.kvali.example/lyon", NULL);
    guest(e, "Amélie Fournier", "amelie.fournier@museedufil.example", 1, true); guest(e, "Davit Lomidze", "davit@kvali.example", 3, false); guest(e, "Mariam Kobalia", mine, 1, false);
    e->my_status = 1;
    set_str(&e->url, "https://meet.kvali.example/lyon");
    set_str(&e->notes, "1. How the drawer closes when nobody closes it\n2. French labels, last round\n3. Who brings the spare motor");
    vec_push(&e->alarms, 10);
    plan(A, "Dinner at Nino's", 0, 20, 0, 150, "Nino's, third floor, the bell does not work", NULL);
    plan(A, "Bookshelf: Giorgi measures the wall", 1, 9, 0, 45, "Home", NULL);
    plan(W, "Focus: loom firmware", workday(1), 13, 0, 180, NULL, NULL);
    plan(A, "Opera with mama", 2, 19, 0, 150, "Opera and Ballet Theatre", NULL);
    plan(A, "Lunch with Jonas (online)", workday(4), 13, 0, 60, "https://meet.lindqvist.example/kerning", NULL);
    plan(A, "Fly to Lisbon", 9, 6, 40, 390, "TBS, terminal 1", NULL);
    plan(A, "Lisbon", 9, 5, 0, 0, NULL, NULL);
    plan(A, "Type walk with Inês", 11, 10, 0, 180, "Largo do Carmo", NULL);
    plan(A, "Fly home", 13, 14, 15, 465, "LIS", NULL);
    e = plan(A, "Nino's birthday", weekday_from(6, 5), 0, 0, 0, NULL, "FREQ=YEARLY");
    vec_push(&e->alarms, 24 * 60);
    model_changed(CH_CALENDAR);
}

// ── Rules, templates, searches, what waits ──────────────────────
static void rule(int account, const char *name, bool on, RuleField f, RuleOp op, const char *value, RuleDo what, int box, int label, bool read) {
    RuleIf i = {f, op, (char *)value, NULL};
    RuleThen t[2] = {{what, box, label, NULL}, {RA_READ, 0, 0, NULL}};
    Rule r = {.account = account, .name = (char *)name, .on = on};
    r.ifs.v = &i; r.ifs.n = 1;
    r.thens.v = t; r.thens.n = read ? 2 : 1;
    rule_save(&r);
}
static int box_named(const char *name) { for (int i = 0; i < box_count(); i++) if (str_eq(box_at(i)->name, name)) return box_at(i)->id; return 0; }
static int label_named(const char *name) { for (int i = 0; i < label_count(); i++) if (str_eq(label_at(i)->name, name)) return label_at(i)->id; return 0; }
static void extras(void) {
    rule(1, "Receipts out of the way", true, RF_SUBJECT, RO_CONTAINS, "receipt", RA_MOVE, box_named("Receipts"), 0, true);
    rule(1, "Letters worth keeping", true, RF_LIST, RO_CONTAINS, "margin", RA_LABEL, 0, label_named("To read"), false);
    rule(2, "Museum", true, RF_FROM, RO_ENDS, "@museedufil.example", RA_COPY, box_named("Musée du Fil"), 0, false);
    rule(1, "Big attachments", false, RF_SIZE, RO_OVER, "10485760", RA_STAR, 0, 0, false);
    template_save(0, "Print quote", "Your print run",
                  "<p>Hello {name},</p><p>thank you for asking. For a run of 100 cards in two colours on cotton paper I need about two weeks, and the price is 380 GEL.</p>"
                  "<p>If that suits you, send me the text and I will set a first proof.</p>", "quote");
    template_save(0, "Not this month", "", "<p>Thank you for thinking of me. I am full until the end of next month and would rather say no than do it badly.</p><p>May I come back to you then?</p>", "full");
    template_save(0, "How to find us", "", "<p>We are at Walnut Row 8, through the green gate and up the wooden stairs. If the dog barks, you are in the right place.</p>", "way");
    search_save("Big attachments", "has:attachment larger:200K");
    search_save("From people, unread", "is:unread -is:newsletter -is:notification");
    static const char *const RECENT[] = {"has:attachment from:tomasz", "lisbon", "from:nino", "invoice"};
    for (int i = 0; i < COUNT(RECENT); i++) search_remember(RECENT[i]);
    act_block("deals@supersavers.example", true);
    vacation_set(1, &(Vacation){false, demo_day(9, 0, 0), demo_day(14, 0, 0), "In Lisbon until next week",
                                "Hello,\n\nI am in Lisbon and looking at old shop signs instead of my mail. I will answer when I am back.\n\nMariam"});
    // A letter that leaves tomorrow morning
    Draft d = {.account = 1, .identity = "id-letters", .subject = "Proofs are dry", .send_at = demo_day(1, 9, 0),
               .html = "<p>Dear Tomasz,</p><p>the proofs are dry and they are lovely. The small caps hold at six points, which I would not have believed a month ago.</p>"
                       "<p>Two notes: the red could be a touch deeper, and the ო in the second line sits a hair too low. Otherwise: print!</p><p>Mariam</p>"};
    Addr to = {"Tomasz Wiśniewski", "tomasz@oficyna.example"};
    d.to.v = &to; d.to.n = 1;
    mail_send(&d, 0);
}
void demo_fill(void) {
    pthread_t painter;
    bool beside = !pthread_create(&painter, NULL, faces_paint, NULL);
    if (!beside) faces_paint(NULL);
    accounts();
    contacts();
    demo_letters();
    calendars();
    extras();
    act_reset(); // setting it all up is nothing to take back
    while (pending.n) { // and nothing waits, except the letter for tomorrow
        int i = 0;
        while (i < pending.n && pending.v[i]->op->type == OP_SEND) i++;
        if (i >= pending.n) break;
        loop_cancel(pending.v[i]->timer);
        op_done(pending.v[i]);
    }
    if (beside) pthread_join(painter, NULL);
    faces_hang();
}
