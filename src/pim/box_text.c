// Foreign letters, calendars and contacts: taken apart in a box; what comes back is read here with distrust. See sys/box.h.
#include "draw/image_box.h"
#include "pim/mime_code.h"
#include "pim/pim.h"
#include "sys/box.h"

Image *image_from_box(const void *bytes, size_t n, ImageGot *got); // sys/box_image.c
void image_to_box(const Image *im, int was_w, int was_h, int rounds, Buf *out);

// ── Writing, in the box ─────────────────────────────────────────
static void put_u32(Buf *b, u32 v) { buf_add(b, &v, sizeof v); }
static void put_i64(Buf *b, i64 v) { buf_add(b, &v, sizeof v); }
static void put_bytes(Buf *b, const void *p, size_t n) { put_i64(b, (i64)n); if (n) buf_add(b, p, n); }
static void put_str(Buf *b, const char *s) { if (s) put_bytes(b, s, strlen(s)); else put_i64(b, -1); }

// ── Reading, in the program ─────────────────────────────────────
// Whatever does not fit ends the reading: from then on everything is empty, and the caller throws the whole answer away
typedef struct { const char *p, *end; bool bad; } In;
static bool get(In *r, void *out, size_t n) {
    if (r->bad || (size_t)(r->end - r->p) < n) { r->bad = true; memset(out, 0, n); return false; }
    memcpy(out, r->p, n);
    r->p += n;
    return true;
}
static u32 get_u32(In *r) { u32 v; get(r, &v, sizeof v); return v; }
static i64 get_i64(In *r) { i64 v; get(r, &v, sizeof v); return v; }
static i64 get_in(In *r, i64 lo, i64 hi) { i64 v = get_i64(r); if (v < lo || v > hi) { r->bad = true; return CLAMP(0, lo, hi); } return v; }
static bool get_bool(In *r) { return get_in(r, 0, 1); }
static int get_count(In *r, size_t each) { return (int)get_in(r, 0, MIN((i64)((size_t)(r->end - r->p) / each), 1 << 24)); } // each of them takes at least so many bytes
static const char *get_bytes(In *r, size_t *n) {
    i64 k = get_i64(r);
    *n = 0;
    if (r->bad || k < 0 || k > r->end - r->p) { r->bad = true; return NULL; }
    const char *at = r->p;
    r->p += k;
    *n = (size_t)k;
    return at;
}
static char *get_str(In *r, bool raw) { // raw: header lines, in whatever character set they came; else UTF-8, and made so where it is not
    i64 k = get_i64(r);
    if (r->bad || k == -1) return NULL;
    if (k < 0 || k > r->end - r->p || memchr(r->p, 0, (size_t)k)) { r->bad = true; return NULL; }
    const char *s = r->p, *end = s + k;
    r->p = end;
    if (raw) return xstrndup(s, (size_t)k);
    Buf b = {0};
    buf_add(&b, "", 0);
    while (s < end) {
        const char *was = s;
        u32 c = utf8_next(&s, end);
        if (c == 0xFFFD && s - was == 1) buf_utf8(&b, c); else buf_add(&b, was, (size_t)(s - was));
    }
    return b.p;
}

static char *get_line(In *r) { return str_line(get_str(r, false)); } // names, titles, addresses: never more than a line, whatever the box says

// ── Letters ─────────────────────────────────────────────────────
// raw points into bytes that an ancestor holds: the letter itself, a copy that a node owns, or a decoded body. They stand in a
// stack on both sides, so that only a place in it is told. The letter does not come back: the program has it, and what a
// signature is checked against is cut out of its own copy
typedef struct { const char *p; size_t n; } Held;
typedef struct { Held v[200]; int n; } Holds;
enum { DEEP = 80 }; // the parser stops far before this

static void put_mime(Buf *b, const Mime *m, Holds *h, int depth) {
    const int was = h->n;
    size_t own_n;
    const char *own = mime_own(m, &own_n);
    put_u32(b, own && depth);
    if (own && depth) put_bytes(b, own, own_n);
    if (own) h->v[h->n++] = (Held){own, own_n};
    int at = h->n - 1;
    while (at > 0 && !((uintptr_t)m->raw >= (uintptr_t)h->v[at].p && (uintptr_t)m->raw + m->raw_n <= (uintptr_t)h->v[at].p + h->v[at].n)) at--;
    put_u32(b, (u32)at); put_i64(b, m->raw - h->v[at].p); put_i64(b, (i64)m->raw_n);
    put_str(b, m->type); put_str(b, m->name); put_str(b, m->cid); put_str(b, m->charset); put_str(b, m->disposition);
    put_str(b, m->encoding); put_str(b, m->protocol); put_str(b, m->boundary); put_str(b, m->headers);
    put_i64(b, m->flowed);
    put_bytes(b, m->body.p, m->body.n);
    h->v[h->n++] = (Held){m->body.p, m->body.n};
    int kids = 0;
    for (const Mime *c = m->child; c; c = c->next) kids++;
    put_i64(b, kids);
    for (const Mime *c = m->child; c; c = c->next) put_mime(b, c, h, depth + 1);
    h->n = was;
}
static Mime *get_mime(In *r, Holds *h, int depth, int *parts, char *letter, size_t letter_n) {
    if (depth > DEEP || h->n + 2 > COUNT(h->v)) { r->bad = true; free(letter); return NULL; }
    const int was = h->n;
    char *own = letter;
    size_t own_n = letter_n;
    if (get_u32(r)) {
        const char *s = get_bytes(r, &own_n);
        if (letter) r->bad = true; else own = xstrndup(s ? s : "", own_n);
    }
    Mime *m = mime_new(own, own_n);
    ++*parts;
    if (own) h->v[h->n++] = (Held){own, own_n};
    u32 at = get_u32(r);
    i64 from = get_i64(r), n = get_i64(r);
    if (at >= (u32)h->n) r->bad = true;
    else if (from < 0 || n < 0 || (size_t)from > h->v[at].n || (size_t)n > h->v[at].n - (size_t)from) r->bad = true;
    if (r->bad) return m;
    m->raw = h->v[at].p ? h->v[at].p + from : ""; m->raw_n = h->v[at].p ? (size_t)n : 0;
    m->type = get_line(r); m->name = get_line(r); m->cid = get_line(r); m->charset = get_line(r); m->disposition = get_line(r);
    m->encoding = get_line(r); m->protocol = get_line(r); m->boundary = get_str(r, true); m->headers = get_str(r, true);
    if (!m->type || !m->headers) r->bad = true; // the readers of a tree count on these two
    m->flowed = get_bool(r);
    size_t k;
    const char *body = get_bytes(r, &k);
    if (body) buf_add(&m->body, body, k);
    h->v[h->n++] = (Held){m->body.p, m->body.n};
    int kids = get_count(r, 100);
    Mime **last = &m->child;
    for (int i = 0; i < kids && !r->bad; i++) if ((*last = get_mime(r, h, depth + 1, parts, NULL, 0))) last = &(*last)->next;
    h->n = was;
    return m;
}
static void put_addrs(Buf *b, const Addrs *a) { put_i64(b, a->n); for (int i = 0; i < a->n; i++) { put_str(b, a->v[i].name); put_str(b, a->v[i].email); } }
static void get_addrs(In *r, Addrs *a) {
    for (int n = get_count(r, 16); n-- > 0 && !r->bad;) { Addr x = {get_line(r), NULL}; x.email = get_line(r); vec_push(a, x); }
}
static void put_email(Buf *b, const Email *e) {
    put_addrs(b, &e->from); put_addrs(b, &e->to); put_addrs(b, &e->cc); put_addrs(b, &e->bcc); put_addrs(b, &e->reply_to);
    put_str(b, e->subject); put_str(b, e->preview); put_str(b, e->message_id); put_str(b, e->in_reply_to); put_str(b, e->references);
    put_str(b, e->html); put_str(b, e->text); put_str(b, e->headers); put_str(b, e->list_unsub); put_str(b, e->list_unsub_post); put_str(b, e->list_id);
    put_i64(b, e->date); put_i64(b, e->sent); put_i64(b, (i64)e->size); put_i64(b, e->flags); put_i64(b, e->flowed);
    put_i64(b, e->spf); put_i64(b, e->dkim); put_i64(b, e->dmarc); put_i64(b, e->judged);
    put_i64(b, e->files.n);
    for (int i = 0; i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        put_str(b, f->part); put_str(b, f->blob); put_str(b, f->name); put_str(b, f->type); put_str(b, f->cid); put_i64(b, (i64)f->size); put_i64(b, f->inline_);
    }
}
#define EARLIEST -62135596800ll // the year 1
#define LATEST 253402300799ll   // the end of 9999
static Email *get_email(In *r, int parts) {
    Email *e = xcalloc(1, sizeof *e);
    get_addrs(r, &e->from); get_addrs(r, &e->to); get_addrs(r, &e->cc); get_addrs(r, &e->bcc); get_addrs(r, &e->reply_to);
    e->subject = get_line(r); e->preview = get_line(r); e->message_id = get_line(r); e->in_reply_to = get_line(r); e->references = get_line(r);
    e->html = get_str(r, false); e->text = get_str(r, false); e->headers = get_str(r, true); e->list_unsub = get_line(r); e->list_unsub_post = get_line(r); e->list_id = get_line(r);
    e->date = get_in(r, EARLIEST, LATEST); e->sent = get_in(r, EARLIEST, LATEST); e->size = (u64)get_in(r, 0, 1ll << 40);
    e->flags = (u32)get_in(r, 0, UINT32_MAX) & MIME_FLAGS; e->flowed = get_bool(r);
    e->spf = (int)get_in(r, 0, 2); e->dkim = (int)get_in(r, 0, 2); e->dmarc = (int)get_in(r, 0, 2); e->judged = get_bool(r);
    e->body = BODY_READY;
    for (int n = get_count(r, 56); n-- > 0 && !r->bad;) {
        Attachment f = {0};
        f.part = get_line(r); f.blob = get_line(r); f.name = get_line(r); f.type = get_line(r); f.cid = get_line(r);
        f.size = (u64)get_in(r, 0, 1ll << 40); f.inline_ = get_bool(r);
        vec_push(&e->files, f);
        int k = -1;
        char tail;
        if (!f.blob || sscanf(f.blob, "part:%9d%c", &k, &tail) != 1 || k < 0 || k >= parts) r->bad = true; // names one of the parts, and nothing else
    }
    if (!e->subject || !e->headers) r->bad = true;
    return e;
}
static void email_drop(Email *e) {
    if (!e) return;
    char *s[] = {e->subject, e->preview, e->message_id, e->in_reply_to, e->references, e->html, e->text, e->headers, e->list_unsub, e->list_unsub_post, e->list_id};
    for (int i = 0; i < COUNT(s); i++) free(s[i]);
    Addrs *a[] = {&e->from, &e->to, &e->cc, &e->bcc, &e->reply_to};
    for (int i = 0; i < COUNT(a); i++) { for (int k = 0; k < a[i]->n; k++) { free(a[i]->v[k].name); free(a[i]->v[k].email); } vec_free(a[i]); }
    for (int i = 0; i < e->files.n; i++) { Attachment *f = &e->files.v[i]; free(f->part); free(f->blob); free(f->name); free(f->type); free(f->cid); }
    vec_free(&e->files);
    free(e);
}
void box_do_mime(const u8 *p, size_t n, Buf *out) {
    if (!n) return;
    bool mail = *p;
    Mime *m = mime_parse((const char *)p + 1, n - 1);
    Holds h = {0};
    size_t own;
    mime_own(m, &own);
    put_i64(out, (i64)(n - 1 - own)); // what was cut off before the beginning
    put_mime(out, m, &h, 0);
    if (mail) {
        Email *e = xcalloc(1, sizeof *e);
        mime_to_email(m, e);
        put_email(out, e);
        email_drop(e);
    }
    mime_free(m);
}
Mime *mime_from_box(const char *p, size_t n, const Buf *b, Email **mail) {
    In r = {b->p, b->p + b->n, false};
    size_t cut = (size_t)get_in(&r, 0, (i64)n);
    Holds h = {0};
    int parts = 0;
    char *letter = mime_old_lines(p + cut, n - cut);
    Mime *m = get_mime(&r, &h, 0, &parts, letter, n - cut);
    Email *e = mail && !r.bad ? get_email(&r, parts) : NULL;
    if (!r.bad && r.p == r.end) { if (mail) *mail = e; return m; }
    mime_free(m);
    email_drop(e);
    return NULL;
}
static void wipe_text(Buf *b) { // it may have been decrypted a moment ago
    explicit_bzero(b->p, b->cap);
    buf_free(b);
}
static double seconds_for(size_t n) { return 8 + (double)n / 2e6; }
Mime *mime_foreign(const char *p, size_t n, Email **mail) {
    if (mail) *mail = NULL;
    if (n > 250u << 20) return NULL;
    Buf in = {0}, out = {0};
    buf_ch(&in, mail != NULL);
    if (n) buf_add(&in, p, n);
    Mime *m = box_job(JOB_MIME, in.p, in.n, NULL, seconds_for(n), &out, NULL) ? mime_from_box(p, n, &out, mail) : NULL;
    wipe_text(&in);
    if (out.p) wipe_text(&out);
    return m;
}

// ── Calendars ───────────────────────────────────────────────────
void box_do_ics(const u8 *p, size_t n, Buf *out) {
    CalEvent **v = NULL;
    char method[16] = "";
    int k = ics_parse((const char *)p, n, &v, method);
    put_str(out, method), put_i64(out, *ics_cut());
    put_i64(out, k);
    for (int i = 0; i < k; i++) {
        const CalEvent *e = v[i];
        put_str(out, e->uid); put_str(out, e->title); put_str(out, e->place); put_str(out, e->notes); put_str(out, e->url); put_str(out, e->zone); put_str(out, e->zone_odd); put_str(out, e->rrule);
        put_i64(out, e->start); put_i64(out, e->end); put_i64(out, e->recurrence);
        put_i64(out, e->all_day); put_i64(out, e->busy); put_i64(out, e->cancelled); put_i64(out, e->my_status); put_i64(out, e->sequence); put_i64(out, CLAMP(e->stamp, 0, LATEST));
        put_i64(out, e->exdates.n); for (int j = 0; j < e->exdates.n; j++) put_i64(out, e->exdates.v[j]);
        put_i64(out, e->alarms.n); for (int j = 0; j < e->alarms.n; j++) put_i64(out, e->alarms.v[j]);
        put_i64(out, e->guests.n);
        for (int j = 0; j < e->guests.n; j++) { const Guest *g = &e->guests.v[j]; put_str(out, g->name); put_str(out, g->email); put_i64(out, g->status); put_i64(out, g->organizer); put_i64(out, g->optional); }
        ics_event_free(v[i]);
    }
    if (k) free(v);
}
static CalEvent *get_event(In *r) {
    CalEvent *e = xcalloc(1, sizeof *e);
    e->uid = get_line(r); e->title = get_line(r); e->place = get_line(r); e->notes = get_str(r, false); e->url = get_line(r); e->zone = get_line(r); e->zone_odd = get_line(r); e->rrule = get_str(r, false);
    e->start = get_in(r, EARLIEST, LATEST); e->end = get_in(r, EARLIEST, LATEST); e->recurrence = get_in(r, EARLIEST, LATEST);
    e->all_day = get_bool(r); e->busy = get_bool(r); e->cancelled = get_bool(r); e->my_status = (int)get_in(r, 0, 3); e->sequence = (int)get_in(r, INT32_MIN, INT32_MAX); e->stamp = get_in(r, 0, LATEST);
    for (int n = get_count(r, 8); n-- > 0 && !r->bad;) vec_push(&e->exdates, get_in(r, EARLIEST, LATEST));
    for (int n = get_count(r, 8); n-- > 0 && !r->bad;) vec_push(&e->alarms, (int)get_in(r, INT32_MIN, INT32_MAX));
    for (int n = get_count(r, 40); n-- > 0 && !r->bad;) {
        Guest g = {.name = get_line(r)};
        g.email = get_line(r); g.status = (int)get_in(r, 0, 3); g.organizer = get_bool(r); g.optional = get_bool(r);
        vec_push(&e->guests, g);
    }
    return e;
}
int ics_from_box(const Buf *b, CalEvent ***out, char method[16]) {
    In r = {b->p, b->p + b->n, false};
    Vec(CalEvent *) v = {0};
    char *m = get_str(&r, false);
    *ics_cut() = get_bool(&r);
    for (int n = get_count(&r, 100); n-- > 0 && !r.bad;) vec_push(&v, get_event(&r));
    bool ok = !r.bad && r.p == r.end && m;
    if (method) snprintf(method, 16, "%s", ok ? m : "");
    free(m);
    if (!ok) { for (int i = 0; i < v.n; i++) ics_event_free(v.v[i]); vec_free(&v); }
    *out = v.v;
    return ok ? v.n : -1;
}
int ics_foreign(const char *p, size_t n, CalEvent ***out, char method[16], double seconds) {
    Buf b = {0};
    *out = NULL;
    if (method) *method = 0;
    *ics_cut() = false;
    int k = n <= 250u << 20 && box_work(JOB_ICS, p, n, seconds, &b) ? ics_from_box(&b, out, method) : -1;
    buf_free(&b);
    return k;
}

// ── People ──────────────────────────────────────────────────────
// Their photos can fill gigabytes together, so they come in several answers, and each is freed as soon as it is written
static void put_fields(Buf *b, const Field *v, int n) { put_i64(b, n); for (int i = 0; i < n; i++) { put_str(b, v[i].label); put_str(b, v[i].value); } }
static void put_contact(Buf *b, const Contact *c) {
    put_str(b, c->name); put_str(b, c->company); put_str(b, c->title); put_str(b, c->nickname); put_str(b, c->notes);
    put_fields(b, c->emails.v, c->emails.n); put_fields(b, c->phones.v, c->phones.n); put_fields(b, c->addresses.v, c->addresses.n); put_fields(b, c->links.v, c->links.n);
    put_i64(b, c->birthday); put_i64(b, c->favorite); put_i64(b, c->is_group); put_str(b, c->card);
    put_i64(b, c->members.n); for (int j = 0; j < c->members.n; j++) put_i64(b, c->members.v[j]);
    Buf im = {0};
    const Image *photo = c->photo;
    if (photo) image_to_box(photo, photo->w, photo->h, -1, &im);
    put_bytes(b, im.p, im.n);
    buf_free(&im);
}
void vcard_box(BoxEnd *end, const u8 *p, size_t n) {
    Contact **v = NULL;
    int k = vcard_parse((const char *)p, n, &v);
    Buf b = {0};
    put_i64(&b, k), put_str(&b, vcard_set()->set), put_i64(&b, vcard_set()->sure), put_i64(&b, vcard_set()->cut);
    for (int i = 0; i < k; i++) {
        put_contact(&b, v[i]);
        vcard_contact_free(v[i]);
        if (b.n < 8 << 20 && i < k - 1) continue;
        if (!box_write(end, b.p, b.n)) return;
        b.n = 0;
    }
    if (!k) box_write(end, b.p, b.n);
}
static void get_fields(In *r, void *to, bool line) {
    struct { Field *v; int n, cap; } *t = to;
    for (int n = get_count(r, 16); n-- > 0 && !r->bad;) { Field f = {.label = get_line(r)}; f.value = line ? get_line(r) : get_str(r, false); if (!f.label) f.label = xstrdup(""); if (!f.value) r->bad = true; vec_push(t, f); }
}
static Contact *get_contact(In *r, int all) {
    Contact *c = xcalloc(1, sizeof *c);
    c->name = get_line(r); c->company = get_line(r); c->title = get_line(r); c->nickname = get_line(r); c->notes = get_str(r, false);
    get_fields(r, &c->emails, true); get_fields(r, &c->phones, true); get_fields(r, &c->addresses, false); get_fields(r, &c->links, true); // a postal address has lines
    c->birthday = (int)get_in(r, 0, 99991231); c->favorite = get_bool(r); c->is_group = get_bool(r); c->card = get_str(r, false);
    for (int n = get_count(r, 8); n-- > 0 && !r->bad;) vec_push(&c->members, (int)get_in(r, -(i64)all, -1)); // places in the file
    size_t n;
    const char *im = get_bytes(r, &n);
    if (n) { c->photo = image_from_box(im, n, NULL); if (!c->photo) r->bad = true; }
    if (!c->name) r->bad = true;
    return c;
}
static int vcards_from_box(In *r, int *all, int have, void *to) { // one answer; *all is in the first, and the character set
    struct { Contact **v; int n, cap; } *t = to;
    if (*all < 0) {
        *all = (int)get_in(r, 0, 1 << 24);
        char *set = get_line(r);
        snprintf(vcard_set()->set, sizeof vcard_set()->set, "%.15s", set ? set : "");
        free(set);
        vcard_set()->sure = get_bool(r), vcard_set()->cut = get_bool(r);
    }
    while (!r->bad && r->p < r->end && t->n < *all) vec_push(t, get_contact(r, *all));
    return !r->bad && r->p == r->end && (t->n > have || !*all);
}
int vcard_foreign(const char *p, size_t n, Contact ***out, double seconds) {
    Vec(Contact *) v = {0};
    *out = NULL;
    *vcard_set() = (VcardSet){.sure = true};
    Box *b = n <= 250u << 20 ? box_take(BOX_TEXT) : NULL;
    if (!b) return -1;
    u32 job = JOB_VCARD;
    double until = now_s() + MAX(seconds, BOX_PATIENCE); // as box_work
    box_allow_cpu(b, seconds + 1);
    bool ok = box_send_parts(b, &job, sizeof job, p, n);
    Buf got = {0};
    int all = -1;
    while (ok && (all < 0 || v.n < all)) {
        ok = box_receive(b, &got, MAX(until - now_s(), 0)) == 1;
        In r = {got.p, got.p + got.n, false};
        ok = ok && vcards_from_box(&r, &all, v.n, &v);
    }
    buf_free(&got);
    box_free(b);
    if (!ok) { for (int i = 0; i < v.n; i++) vcard_contact_free(v.v[i]); vec_free(&v); }
    *out = v.v;
    return ok ? v.n : -1;
}
