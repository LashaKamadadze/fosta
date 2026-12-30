// JMAP objects ↔ the model's structs: RFC 8621 (mail), JSCalendar (RFC 8984 and
// its revision), JSContact (RFC 9553). No network, no state.
#include "mail/jmap.h"
#include "crypto/crypto.h"
#include "draw/image.h"
#include "pim/pim.h"
#include <ctype.h>
#include <limits.h>
#include <unistd.h>

// ── Ops ─────────────────────────────────────────────────────────
Op *op_new(OpType t, int account) {
    Op *o = xcalloc(1, sizeof *o);
    o->type = t;
    o->account = account;
    return o;
}
void op_id(Op *o, char ***list, int *n, int account, const char *jid) {
    if (account != o->account) o->foreign = true;
    o->whose++;
    op_word(o, list, n, jid);
}
void op_moves(Op *o, int account, const char *jid) { o->from = account; free(o->from_jid); o->from_jid = xstrdup(jid); }
void op_word(Op *o, char ***list, int *n, const char *id) {
    (void)o;
    if (!(*n & (*n - 1))) *list = xrealloc(*list, (size_t)MAX(*n * 2, 1) * sizeof **list); // grows at powers of two
    (*list)[(*n)++] = xstrdup(id);
}
void op_free(Op *o) {
    if (!o) return;
    for (int i = 0; i < o->n; i++) free(o->jids[i]);
    for (int i = 0; i < o->n_add; i++) free(o->add[i]);
    for (int i = 0; i < o->n_remove; i++) free(o->remove[i]);
    free(o->jids); free(o->add); free(o->remove); free(o->kind); free(o->name); free(o->parent); free(o->json); free(o->from_jid);
    if (o->draft) { draft_free(o->draft); free(o->draft); }
    free(o);
}

// ── Keywords ────────────────────────────────────────────────────
void kw_snooze(char out[40], i64 until) { snprintf(out, 40, KW_SNOOZE "%lld", (long long)until); }
i64 kw_snooze_time(const char *kw) { return str_istarts(kw, KW_SNOOZE) ? strtoll(kw + strlen(KW_SNOOZE), NULL, 10) : 0; }

static const struct { u32 flag; const char *kw; } FLAGS[] = {
    {F_SEEN, "$seen"}, {F_STAR, "$flagged"}, {F_ANSWERED, "$answered"}, {F_FORWARDED, "$forwarded"}, {F_DRAFT, "$draft"}, {F_JUNK, "$junk"},
    {F_MUTED, "$muted"}, {F_PINNED, "$pinned"}, {F_IMPORTANT, "$important"}};
const char *kw_of_flag(u32 flag) {
    for (int i = 0; i < COUNT(FLAGS); i++) if (FLAGS[i].flag == flag) return FLAGS[i].kw;
    return NULL;
}
u32 flag_of_kw(const char *kw) {
    for (int i = 0; i < COUNT(FLAGS); i++) if (str_ieq(FLAGS[i].kw, kw)) return FLAGS[i].flag;
    return 0;
}

// ── Small helpers ───────────────────────────────────────────────
static void set(char **p, const char *s) {
    char *n = s && *s ? xstrdup(s) : NULL;
    free(*p);
    *p = n;
}
static char *line(const char *s) { return str_line(xstrdup(s)); } // of a stranger, or of the store, where it may lie from before
static void set_line(char **p, const char *s) { set(p, s); if (*p && !*str_line(*p)) set(p, NULL); }
static bool no_width(u32 c) { return c == 0xAD || c == 0x34F || (c >= 0x200B && c <= 0x200F) || (c >= 0x2060 && c <= 0x2064) || c == 0xFEFF; }
char *few_spaces(char *s) {
    if (!s) return NULL;
    char *out = s;
    for (const char *p = s, *end = s + strlen(s); p < end;) {
        const char *from = p, *to = p;
        bool gap = false;
        for (const char *q = p; q < end;) { // a run of both kinds, with at least one space in it: a joiner between two letters stays
            u32 c = utf8_next(&q, end);
            if (!cp_is_space(c) && !no_width(c)) break;
            gap |= cp_is_space(c);
            to = q;
        }
        if (gap) { if (out > s) *out++ = ' '; p = to; continue; }
        if (to == from) utf8_next(&to, end);
        while (from < to) *out++ = *from++;
        p = to;
    }
    *out = 0;
    return s;
}
static const Json *first(const Json *o) { return o && (o->type == J_OBJ || o->type == J_ARR) ? o->child : NULL; }
static bool is_null(const Json *j) { return !j || j->type == J_NULL; }
void jmap_addrs_from_json(const Json *list, Addrs *out) {
    for (const Json *a = first(list); a; a = a->next) {
        const char *email = json_str(a, "email"), *name = json_str(a, "name");
        if (!email && !name) continue;
        Addr x = {NULL, line(email ? email : "")};
        set_line(&x.name, name);
        vec_push(out, x);
    }
}
void jmap_addrs_write(JW *w, const char *key, const Addrs *a) {
    jw_key(w, key);
    if (!a->n) { jw_null(w); return; }
    jw_arr(w);
    for (int i = 0; i < a->n; i++) {
        jw_obj(w);
        jw_kstr(w, "name", a->v[i].name && *a->v[i].name ? a->v[i].name : NULL);
        jw_kstr(w, "email", a->v[i].email);
        jw_end_obj(w);
    }
    jw_end_arr(w);
}
static bool addrs_same(const Addrs *a, const Addrs *b) {
    if (a->n != b->n) return false;
    for (int i = 0; i < a->n; i++) if (!str_eq(a->v[i].name, b->v[i].name) || !str_eq(a->v[i].email, b->v[i].email)) return false;
    return true;
}
// A header on one line, without the blanks around it
static char *header_line(const Json *o, const char *key) {
    const char *s = json_str(o, key);
    if (!s) return NULL;
    Buf b = {0};
    buf_str(&b, "");
    for (bool space = true; *s; s++) {
        bool blank = *s == ' ' || *s == '\t' || *s == '\r' || *s == '\n';
        if (!blank || !space) buf_ch(&b, blank ? ' ' : *s);
        space = blank;
    }
    while (b.n && b.p[b.n - 1] == ' ') b.p[--b.n] = 0;
    if (!b.n) buf_free(&b);
    return str_line(b.p);
}
static char *join_ids(const Json *list) { // "<a@x> <b@x>"
    Buf b = {0};
    for (const Json *i = first(list); i; i = i->next) if (i->type == J_STR) buf_fmt(&b, "%s<%s>", b.n ? " " : "", i->str);
    return str_line(b.p);
}
static const char *mailto(const char *s) { return str_istarts(s, "mailto:") ? s + 7 : s; }

// ── Mailboxes and accounts ──────────────────────────────────────
Role jmap_role_from_name(const char *role) {
    static const char *const NAMES[] = {[ROLE_INBOX] = "inbox", [ROLE_ARCHIVE] = "archive", [ROLE_DRAFTS] = "drafts", [ROLE_SENT] = "sent",
                                        [ROLE_TRASH] = "trash", [ROLE_JUNK] = "junk", [ROLE_SNOOZED] = "snoozed", [ROLE_SCHEDULED] = "scheduled",
                                        [ROLE_TEMPLATES] = "templates"};
    for (int i = 1; role && i < COUNT(NAMES); i++) if (str_ieq(NAMES[i], role)) return (Role)i;
    return ROLE_NONE;
}
void jmap_box_from_json(const Json *j, Mailbox *b) {
    free(b->name);
    b->name = line(json_str(j, "name"));
    b->role = jmap_role_from_name(json_str(j, "role"));
    b->unread = (int)CLAMP(json_int(j, "unreadEmails", 0), 0, INT_MAX);
    b->total = (int)CLAMP(json_int(j, "totalEmails", 0), 0, INT_MAX);
    b->sort = (int)CLAMP(json_int(j, "sortOrder", 0), 0, INT_MAX);
    b->subscribed = json_bool(j, "isSubscribed", true);
    const Json *r = json_get(j, "myRights");
    b->may_rename = json_bool(r, "mayRename", true);
    b->may_delete = json_bool(r, "mayDelete", true);
    b->may_add = json_bool(r, "mayAddItems", true);
    b->may_remove = json_bool(r, "mayRemoveItems", true);
    b->may_seen = json_bool(r, "maySetSeen", true);
    b->may_keywords = json_bool(r, "maySetKeywords", true);
    b->may_child = json_bool(r, "mayCreateChild", true);
}
void jmap_identity_from_json(const Json *j, Identity *i) {
    *i = (Identity){.id = xstrdup(json_str(j, "id")), .name = line(json_str(j, "name")), .email = line(json_str(j, "email"))};
    const char *html = json_str(j, "htmlSignature"), *text = json_str(j, "textSignature");
    Buf b = {0};
    if (html && *html) buf_str(&b, html);
    else for (const char *s = text; s && *s; s++) {
        if (*s == '\n') buf_str(&b, "<br>");
        else if (*s == '<') buf_str(&b, "&lt;");
        else if (*s == '&') buf_str(&b, "&amp;");
        else if (*s != '\r') buf_ch(&b, *s);
    }
    i->signature_html = b.p ? b.p : xstrdup("");
    jmap_addrs_from_json(json_get(j, "replyTo"), &i->reply_to);
    jmap_addrs_from_json(json_get(j, "bcc"), &i->bcc);
}
void jmap_signature_text(const char *s, Buf *out) { // of a signature: good enough for the plain part
    static const struct { const char *name; char c; } ENT[] = {{"&lt;", '<'}, {"&gt;", '>'}, {"&amp;", '&'}, {"&quot;", '"'}, {"&#39;", '\''}, {"&nbsp;", ' '}};
    while (s && *s) {
        if (*s == '<') {
            if (str_istarts(s, "<br") || str_istarts(s, "</p") || str_istarts(s, "</div") || str_istarts(s, "</tr")) buf_ch(out, '\n');
            s += strcspn(s, ">");
            s += *s == '>';
            continue;
        }
        int k = 0;
        while (k < COUNT(ENT) && !str_istarts(s, ENT[k].name)) k++;
        if (k < COUNT(ENT)) { buf_ch(out, ENT[k].c); s += strlen(ENT[k].name); }
        else buf_ch(out, *s++);
    }
    while (out->n && out->p[out->n - 1] == '\n') out->p[--out->n] = 0;
}
char *identity_to_json(const Identity *i, const Identity *old) {
    JW w = {0};
    jw_obj(&w);
    if (!old) jw_kstr(&w, "email", i->email); // cannot change later
    if (!old || !str_eq(old->name, i->name)) jw_kstr(&w, "name", i->name ? i->name : "");
    if (!old || !str_eq(old->signature_html, i->signature_html)) {
        Buf text = {0};
        buf_str(&text, "");
        jmap_signature_text(i->signature_html, &text);
        jw_kstr(&w, "htmlSignature", i->signature_html ? i->signature_html : "");
        jw_kstr(&w, "textSignature", text.p);
        buf_free(&text);
    }
    if (!old || !addrs_same(&old->reply_to, &i->reply_to)) jmap_addrs_write(&w, "replyTo", &i->reply_to);
    if (!old || !addrs_same(&old->bcc, &i->bcc)) jmap_addrs_write(&w, "bcc", &i->bcc);
    jw_end_obj(&w);
    return w.b.p;
}
char *vacation_to_json(const Vacation *v) {
    JW w = {0};
    char t[24];
    jw_obj(&w);
    jw_kbool(&w, "isEnabled", v->on);
    if (v->from) time_iso(t, v->from);
    jw_kstr(&w, "fromDate", v->from ? t : NULL);
    if (v->to) time_iso(t, v->to);
    jw_kstr(&w, "toDate", v->to ? t : NULL);
    jw_kstr(&w, "subject", v->subject && *v->subject ? v->subject : NULL);
    jw_kstr(&w, "textBody", v->text ? v->text : "");
    jw_key(&w, "htmlBody"); jw_null(&w);
    jw_end_obj(&w);
    return w.b.p;
}
void vacation_from_json(const char *json, Vacation *v) {
    Arena a = {0};
    const Json *j = json_parse(&a, json, json ? strlen(json) : 0);
    v->on = json_bool(j, "isEnabled", false);
    v->from = time_parse_iso(json_str(j, "fromDate"));
    v->to = time_parse_iso(json_str(j, "toDate"));
    set_line(&v->subject, json_str(j, "subject"));
    set(&v->text, json_str(j, "textBody"));
    const char *html = json_str(j, "htmlBody");
    if (!v->text && html) {
        Buf b = {0};
        jmap_signature_text(html, &b);
        v->text = b.p;
    }
    arena_free(&a);
}

// ── Emails ──────────────────────────────────────────────────────
const char JMAP_EMAIL_META[] = "[\"id\",\"threadId\",\"mailboxIds\",\"keywords\",\"size\",\"receivedAt\",\"from\",\"to\",\"cc\",\"bcc\",\"replyTo\",\"subject\",\"sentAt\","
    "\"hasAttachment\",\"preview\",\"messageId\",\"inReplyTo\",\"references\",\"attachments\",\"header:List-Id\",\"header:List-Unsubscribe\","
    "\"header:List-Unsubscribe-Post\",\"header:Disposition-Notification-To\",\"header:Content-Type\"]";
const char JMAP_EMAIL_BODY[] = "[\"id\",\"blobId\",\"bodyValues\",\"htmlBody\",\"textBody\",\"attachments\",\"headers\"]";
const char JMAP_BODY_PART[] = "[\"partId\",\"blobId\",\"size\",\"name\",\"type\",\"charset\",\"disposition\",\"cid\",\"header:Content-Type\"]";

char **jmap_arena_keys(Arena *a, const Json *set_, int *n) { // the keys of {"a": true, "b": true}
    *n = 0;
    char **v = arena_alloc(a, (size_t)(set_ ? set_->len : 0) * sizeof *v + 1);
    for (const Json *k = first(set_); k; k = k->next) if (k->key && !(k->type == J_BOOL && !k->b)) v[(*n)++] = arena_strndup(a, k->key, strlen(k->key));
    return v;
}
bool part_sealed(const char *type, const char *name) {
    if (str_ieq(type, "multipart/encrypted") || str_ieq(type, "application/pgp-encrypted") || str_ieq(type, "application/pkcs7-mime") || str_ieq(type, "application/x-pkcs7-mime")) return true;
    // Gateways that do not know the kind leave the name
    return str_ieq(type, "application/octet-stream") && name && (str_ieq(name, "encrypted.asc") || (strlen(name) > 4 && str_ieq(name + strlen(name) - 4, ".p7m")));
}
bool jmap_mail_from_json(Arena *a, const Json *j, Mail *out) {
    const char *id = json_str(j, "id");
    if (!id || !*id) return false;
    *out = (Mail){.jid = arena_strndup(a, id, strlen(id))};
    out->boxes = jmap_arena_keys(a, json_get(j, "mailboxIds"), &out->n_boxes);
    out->kw = jmap_arena_keys(a, json_get(j, "keywords"), &out->n_kw);
    const char *thread = json_str(j, "threadId");
    if (!thread) return true; // only what can change
    Email *e = &out->e;
    out->full = true;
    out->thread = arena_strndup(a, thread, strlen(thread));
    jmap_addrs_from_json(json_get(j, "from"), &e->from);
    jmap_addrs_from_json(json_get(j, "to"), &e->to);
    jmap_addrs_from_json(json_get(j, "cc"), &e->cc);
    jmap_addrs_from_json(json_get(j, "bcc"), &e->bcc);
    jmap_addrs_from_json(json_get(j, "replyTo"), &e->reply_to);
    e->subject = line(json_str(j, "subject"));
    e->preview = few_spaces(line(json_str(j, "preview")));
    e->date = time_parse_iso(json_str(j, "receivedAt"));
    e->sent = time_parse_iso(json_str(j, "sentAt"));
    if (!e->sent) e->sent = e->date;
    e->size = (u64)MAX(json_int(j, "size", 0), 0);
    const Json *mid = first(json_get(j, "messageId"));
    if (mid && mid->type == J_STR) e->message_id = line(mid->str);
    e->in_reply_to = join_ids(json_get(j, "inReplyTo"));
    e->references = join_ids(json_get(j, "references"));
    e->list_id = header_line(j, "header:List-Id");
    e->list_unsub = header_line(j, "header:List-Unsubscribe");
    e->list_unsub_post = header_line(j, "header:List-Unsubscribe-Post");
    if (json_bool(j, "hasAttachment", false)) e->flags |= F_ATTACH;
    if (json_str(j, "header:Disposition-Notification-To")) e->flags |= F_MDN_ASKED;
    for (const Json *f = first(json_get(j, "attachments")); f; f = f->next) {
        const char *t = json_str(f, "type");
        if (str_ieq(t, "text/calendar") || str_ieq(t, "application/ics")) e->flags |= F_INVITE;
    }
    char *type = header_line(j, "header:Content-Type");
    if (str_istarts(type, "multipart/signed")) e->flags |= F_SIGNED;
    if (str_istarts(type, "multipart/encrypted")) e->flags |= F_ENCRYPTED;
    if (str_istarts(type, "application/pkcs7-mime") || str_istarts(type, "application/x-pkcs7-mime"))
        e->flags |= str_ifind(type, "signed-data") ? F_SIGNED : F_ENCRYPTED;
    if (e->flags & F_SIGNED && str_ifind(type, "signed-data")) e->flags |= F_OPAQUE;
    if (!(e->flags & F_ENCRYPTED) && str_istarts(type, "multipart/")) // encrypted within a signature, or within what a list or a gateway has put around it
        for (const Json *f = first(json_get(j, "attachments")); f; f = f->next)
            if (part_sealed(json_str(f, "type"), json_str(f, "name"))) e->flags |= e->flags & F_SIGNED ? F_ENCRYPTED : F_INSIDE;
    if (e->flags & F_ENCRYPTED) e->flags &= ~(u32)F_ATTACH; // its parts are wrapping: whether there are files inside, nobody knows yet
    free(type);
    return true;
}
void jmap_mail_free(Mail *m) { // what the model has not taken
    Email *e = &m->e;
    Addrs *lists[] = {&e->from, &e->to, &e->cc, &e->bcc, &e->reply_to};
    for (int i = 0; i < COUNT(lists); i++) addrs_free(lists[i]);
    char *all[] = {e->subject, e->preview, e->message_id, e->in_reply_to, e->references, e->list_unsub, e->list_unsub_post, e->list_id};
    for (int i = 0; i < COUNT(all); i++) free(all[i]);
    *e = (Email){0};
}

// On disk: what never changes and what does, apart, so that reading a letter
// writes a few bytes. Lengths and numbers as varints; NULL is length 0.
static void put_num(Buf *b, u64 v) {
    while (v >= 0x80) { buf_ch(b, (char)(v | 0x80)); v >>= 7; }
    buf_ch(b, (char)v);
}
static void put_str(Buf *b, const char *s) {
    size_t n = s ? strlen(s) : 0;
    put_num(b, s ? n + 1 : 0);
    buf_add(b, s, n);
}
static void put_addrs(Buf *b, const Addrs *a) {
    put_num(b, (u64)a->n);
    for (int i = 0; i < a->n; i++) { put_str(b, a->v[i].name); put_str(b, a->v[i].email); }
}
typedef struct { const u8 *p, *end; bool bad; } Reader;
static u64 get_num(Reader *r) {
    u64 v = 0;
    for (int shift = 0; shift < 64; shift += 7) {
        if (r->p >= r->end) { r->bad = true; return 0; }
        u8 c = *r->p++;
        v |= (u64)(c & 0x7F) << shift;
        if (!(c & 0x80)) return v;
    }
    r->bad = true;
    return 0;
}
static bool get_span(Reader *r, const char **s, size_t *n) { // false: NULL
    u64 k = get_num(r);
    if (!k) return false;
    if (--k > (u64)(r->end - r->p)) { r->bad = true; return false; }
    *s = (const char *)r->p;
    *n = (size_t)k;
    r->p += k;
    return true;
}
static char *get_str(Reader *r) {
    const char *s;
    size_t n;
    return get_span(r, &s, &n) ? xstrndup(s, n) : NULL;
}
static char *get_line(Reader *r) { return str_line(get_str(r)); } // it may lie there from a time when nobody looked
static void get_addrs(Reader *r, Addrs *a) {
    u64 n = get_num(r);
    if (n > (u64)(r->end - r->p)) { r->bad = true; return; }
    if (n) { a->v = xmalloc((size_t)n * sizeof *a->v); a->cap = (int)n; }
    while (n-- && !r->bad) {
        char *name = get_line(r), *email = get_line(r);
        a->v[a->n++] = (Addr){name, email ? email : xstrdup("")};
    }
}
enum { STATIC_FLAGS = F_ATTACH | F_INVITE | F_SIGNED | F_ENCRYPTED | F_MDN_ASKED | F_OPAQUE | F_INSIDE, PARTS_SEEN = 1 << 24 }; // PARTS_SEEN: only on disk, stored since the kinds of the parts are looked at
void jmap_mail_pack(const Mail *m, Buf *b) {
    const Email *e = &m->e;
    put_num(b, (u64)e->date); // first, for jmap_mail_packed_date
    put_str(b, m->thread);
    const Addrs *lists[] = {&e->from, &e->to, &e->cc, &e->bcc, &e->reply_to};
    for (int i = 0; i < COUNT(lists); i++) put_addrs(b, lists[i]);
    const char *all[] = {e->subject, e->preview, e->message_id, e->in_reply_to, e->references, e->list_unsub, e->list_unsub_post, e->list_id};
    for (int i = 0; i < COUNT(all); i++) put_str(b, all[i]);
    put_num(b, (u64)e->sent); put_num(b, e->size); put_num(b, (e->flags & STATIC_FLAGS) | PARTS_SEEN);
}
bool jmap_mail_unpack(Arena *a, const char *p, size_t n, Mail *m) {
    Reader r = {(const u8 *)p, (const u8 *)p + n, false};
    Email *e = &m->e;
    const char *t;
    size_t tn;
    i64 date = (i64)get_num(&r);
    if (!get_span(&r, &t, &tn)) return false;
    m->thread = arena_strndup(a, t, tn);
    m->full = true;
    Addrs *lists[] = {&e->from, &e->to, &e->cc, &e->bcc, &e->reply_to};
    for (int i = 0; i < COUNT(lists); i++) get_addrs(&r, lists[i]);
    char **all[] = {&e->subject, &e->preview, &e->message_id, &e->in_reply_to, &e->references, &e->list_unsub, &e->list_unsub_post, &e->list_id};
    for (int i = 0; i < COUNT(all); i++) *all[i] = get_line(&r);
    few_spaces(e->preview);
    e->date = date; e->sent = (i64)get_num(&r); e->size = get_num(&r); e->flags = (u32)get_num(&r);
    if (e->flags & F_SIGNED && !(e->flags & (F_ENCRYPTED | PARTS_SEEN))) e->flags |= F_OPAQUE; // nobody knows what the signature wraps
    e->flags &= STATIC_FLAGS;
    if (r.bad) jmap_mail_free(m);
    return !r.bad;
}
i64 jmap_mail_packed_date(const char *p, size_t n) {
    Reader r = {(const u8 *)p, (const u8 *)p + n, false};
    return (i64)get_num(&r);
}
void jmap_mail_pack_state(const Mail *m, Buf *b) {
    put_num(b, (u64)m->n_boxes);
    for (int i = 0; i < m->n_boxes; i++) put_str(b, m->boxes[i]);
    put_num(b, (u64)m->n_kw);
    for (int i = 0; i < m->n_kw; i++) put_str(b, m->kw[i]);
}
static char **get_list(Arena *a, Reader *r, int *n) {
    u64 k = get_num(r);
    *n = 0;
    if (k > (u64)(r->end - r->p)) { r->bad = true; return NULL; }
    char **v = arena_alloc(a, (size_t)k * sizeof *v + 1);
    const char *s;
    size_t sn;
    while (k-- && get_span(r, &s, &sn)) v[(*n)++] = arena_strndup(a, s, sn);
    return v;
}
bool jmap_mail_unpack_state(Arena *a, const char *p, size_t n, Mail *m) {
    Reader r = {(const u8 *)p, (const u8 *)p + n, false};
    m->boxes = get_list(a, &r, &m->n_boxes);
    m->kw = get_list(a, &r, &m->n_kw);
    return !r.bad;
}

// ── Bodies ──────────────────────────────────────────────────────
static void escape_html(Buf *b, const char *s) {
    for (; *s; s++) {
        if (*s == '<') buf_str(b, "&lt;");
        else if (*s == '>') buf_str(b, "&gt;");
        else if (*s == '&') buf_str(b, "&amp;");
        else buf_ch(b, *s);
    }
}
static const char *part_value(const Json *email, const Json *part) {
    const char *id = json_str(part, "partId");
    return id ? json_str(json_get(json_get(email, "bodyValues"), id), "value") : NULL;
}
static void add_file(Email *e, const Json *p, bool in_body) {
    const char *cid = json_str(p, "cid"), *blob = json_str(p, "blobId"), *type = json_str(p, "type"), *d = json_str(p, "disposition");
    if (!blob) return;
    if (cid && *cid == '<') cid++;
    size_t cn = cid ? strcspn(cid, ">") : 0;
    vec_push(&e->files, ((Attachment){.part = xstrdup(json_str(p, "partId")), .blob = xstrdup(blob), .name = line(json_str(p, "name")),
             .type = line(type ? type : "application/octet-stream"), .cid = cn ? xstrndup(cid, cn) : NULL, .size = (u64)MAX(json_int(p, "size", 0), 0),
             .inline_ = in_body || (cn && !str_ieq(d, "attachment"))}));
}
// The value of one method in a resinfo list: "pass", "fail"...
static int verdict(const char *word, size_t n) {
    static const struct { const char *w; int v; } WORDS[] = {{"pass", 1}, {"fail", 2}, {"softfail", 2}, {"hardfail", 2}, {"permerror", 2}, {"policy", 2}};
    for (int i = 0; i < COUNT(WORDS); i++) if (strlen(WORDS[i].w) == n && str_istarts(word, WORDS[i].w)) return WORDS[i].v;
    return 0;
}
// The part of a name that somebody owns: "mail.example.co.uk" is example.co.uk
static const char *owned(const char *host) {
    static const char second[] = " co com net org gov edu ac or ne go gob nom mil ";
    const char *dot[3] = {host, host, host};
    int n = 0;
    for (const char *p = host + strlen(host); p > host && n < 3; p--) if (p[-1] == '.') dot[n++] = p;
    if (n < 2) return host;
    char t[16];
    snprintf(t, sizeof t, " %.*s ", (int)MIN(dot[0] - 1 - dot[1], 12), dot[1]);
    return strlen(dot[0]) == 2 && str_ifind(second, t) ? n == 3 ? dot[2] : host : dot[1];
}
// Passed for whom? Anyone can sign a letter, but only as himself: it proves something
// about the sender one sees when it was his domain (alignment, RFC 7489, 3.1)
static bool for_sender(const char *item, const char *field, const Email *e) {
    const char *at = e->from.n && e->from.v[0].email ? strrchr(e->from.v[0].email, '@') : NULL, *v = item;
    size_t fn = strlen(field);
    char who[256];
    while ((v = str_ifind(v, field)) && !(v > item && (u8)v[-1] <= ' ' && v[fn] == '=')) v += fn;
    if (!v || !at) return false;
    v += fn + 1;
    v += *v == '"';
    snprintf(who, sizeof who, "%.*s", (int)MIN(strcspn(v, " \t\r\n;\">"), 255), v);
    const char *d = strrchr(who, '@');
    d = d ? d + 1 : who;
    return *d && str_ieq(owned(d), owned(at + 1));
}
static void read_results(const char *s, Email *e) { // RFC 8601, after the server's name
    char *copy = xstrdup(s), *w = copy;
    int depth = 0;
    for (const char *r = copy; *r; r++) { // comments may hold anything: out with them
        if (*r == '(') depth++;
        else if (*r == ')' && depth) depth--;
        else if (!depth) *w++ = *r;
    }
    *w = 0;
    bool spf_from = false;
    for (char *save = NULL, *item = strtok_r(copy, ";", &save); item; item = strtok_r(NULL, ";", &save)) {
        item += strspn(item, " \t\r\n");
        size_t m = strcspn(item, "= \t/");
        const char *eq = strchr(item, '=');
        if (!eq) continue;
        eq += 1 + strspn(eq + 1, " \t");
        int v = verdict(eq, strcspn(eq, " \t\r\n;"));
        if (m == 3 && str_istarts(item, "spf")) { // of the letter's sender rather than of the greeting
            bool from = str_ifind(eq, "smtp.mailfrom");
            if (v == 1 && !for_sender(eq, "smtp.mailfrom", e)) v = 0;
            if (from || !spf_from) e->spf = v;
            spf_from |= from;
        } else if (m == 4 && str_istarts(item, "dkim")) { // one good signature is enough
            if (v == 1 && !for_sender(eq, "header.d", e) && !for_sender(eq, "header.i", e)) v = 0;
            if (v == 1 || !e->dkim) e->dkim = v;
        } else if (m == 5 && str_istarts(item, "dmarc")) e->dmarc = v;
    }
    free(copy);
}
static bool same_site(const char *id, size_t n, const char *host, size_t hn) { // mx1.x.ge and mail.x.ge
    if (!n || !hn) return false;
    if (n == hn && !strncasecmp(id, host, n)) return true;
    const char *a = memchr(id, '.', n), *b = memchr(host, '.', hn);
    if (!a || !b) return false;
    size_t an = n - (size_t)(a - id), bn = hn - (size_t)(b - host);
    return an == bn && memchr(a + 1, '.', an - 1) && !strncasecmp(a, b, an);
}
// Anyone can write such a header into a letter. Ours was added by the last server,
// next to its own Received line: only the first one counts, only above the second
// Received, and only if it names the server that wrote the first.
void jmap_auth_from_headers(const Json *headers, Email *e) {
    const char *by = NULL;
    size_t by_n = 0;
    int received = 0;
    const char *found = NULL;
    for (const Json *h = first(headers); h && received < 2; h = h->next) {
        const char *name = json_str(h, "name"), *v = json_str(h, "value");
        if (!v) continue;
        if (str_ieq(name, "Received") && ++received == 1) {
            for (const char *s = v; (s = str_ifind(s, "by")); s += 2)
                if (s > v && isspace((u8)s[-1]) && isspace((u8)s[2])) {
                    by = s + 2 + strspn(s + 2, " \t\r\n");
                    by_n = strcspn(by, " \t\r\n;(");
                    break;
                }
        } else if (str_ieq(name, "Authentication-Results") && !found) found = v;
    }
    if (!found || !by) return;
    found += strspn(found, " \t\r\n");
    size_t n = strcspn(found, " \t\r\n;(");
    if (!same_site(found, n, by, by_n)) return;
    const char *rest = strchr(found, ';');
    if (rest) read_results(rest + 1, e);
}
void email_clear_body(Email *e) {
    char **all[] = {&e->html, &e->text, &e->headers};
    for (int i = 0; i < COUNT(all); i++) { free(*all[i]); *all[i] = NULL; }
    for (int i = 0; i < e->files.n; i++) {
        Attachment *f = &e->files.v[i];
        free(f->part); free(f->blob); free(f->name); free(f->type); free(f->cid);
    }
    vec_free(&e->files);
}
void jmap_body_from_json(const Json *j, Email *e) {
    email_clear_body(e);
    e->spf = e->dkim = e->dmarc = 0;
    Buf html = {0}, text = {0}, heads = {0};
    bool any_html = false;
    for (const Json *p = first(json_get(j, "htmlBody")); p; p = p->next) any_html |= str_ieq(json_str(p, "type"), "text/html");
    for (const Json *p = first(json_get(j, "htmlBody")); p && any_html; p = p->next) {
        const char *type = json_str(p, "type"), *v = part_value(j, p), *blob = json_str(p, "blobId");
        if (str_ieq(type, "text/html")) buf_str(&html, v);
        else if (str_istarts(type, "image/") && blob) {
            // A picture between the texts: shown where it stands
            add_file(e, p, true);
            Attachment *f = &e->files.v[e->files.n - 1];
            if (!f->cid) { Buf id = {0}; buf_fmt(&id, "part-%s", json_str(p, "partId") ? json_str(p, "partId") : blob); f->cid = id.p; }
            buf_str(&html, "<p><img src=\"cid:");
            escape_html(&html, f->cid);
            buf_str(&html, "\"></p>");
        } else if (v && str_istarts(type, "text/")) { buf_str(&html, "<pre style=\"white-space:pre-wrap\">"); escape_html(&html, v); buf_str(&html, "</pre>"); }
        else add_file(e, p, false);
    }
    for (const Json *p = first(json_get(j, "textBody")); p; p = p->next) {
        const char *type = json_str(p, "type"), *v = part_value(j, p), *ct = json_str(p, "header:Content-Type");
        if (v && !str_ieq(type, "text/html") && str_istarts(type, "text/")) {
            if (text.n && text.p[text.n - 1] != '\n') buf_ch(&text, '\n');
            buf_str(&text, v);
            const char *f = str_ifind(ct, "format=");
            if (f) { f += 7; f += *f == '"'; e->flowed = str_istarts(f, "flowed"); }
        } else if (!any_html && !v) add_file(e, p, str_istarts(type, "image/")); // pictures of a letter without HTML
    }
    for (const Json *p = first(json_get(j, "attachments")); p; p = p->next) add_file(e, p, false);
    for (const Json *h = first(json_get(j, "headers")); h; h = h->next)
        if (json_str(h, "name") && json_str(h, "value")) {
            const char *v = json_str(h, "value");
            buf_fmt(&heads, "%s:%s%s\r\n", json_str(h, "name"), *v == ' ' || *v == '\t' ? "" : " ", v);
        }
    e->html = html.p;
    e->text = text.p;
    e->headers = heads.p;
    jmap_auth_from_headers(json_get(j, "headers"), e);
}

// ── Times of JSCalendar ─────────────────────────────────────────
static const char *local_zone(void) { // "Asia/Tbilisi": what the server is told for "here"
    static char name[128];
    const char *tz = getenv("TZ");
    if (tz && *tz == ':') tz++;
    if (tz && strchr(tz, '/') && *tz != '/') { snprintf(name, sizeof name, "%s", tz); return name; }
    char link[512];
    ssize_t n = readlink("/etc/localtime", link, sizeof link - 1);
    if (n > 0) {
        link[n] = 0;
        const char *z = strstr(link, "zoneinfo/");
        if (z) { snprintf(name, sizeof name, "%.120s", z + 9); return name; }
    }
    return "Etc/UTC";
}
typedef struct { int y, mo, d, h, mi, s; } Local;
static bool local_parse(const char *s, Local *t) {
    *t = (Local){0};
    return s && sscanf(s, "%5d-%2d-%2dT%2d:%2d:%2d", &t->y, &t->mo, &t->d, &t->h, &t->mi, &t->s) == 6 && t->y > 0 && t->y < 10000 && t->mo >= 1 &&
           t->mo <= 12 && t->d >= 1 && t->d <= 31 && t->h >= 0 && t->h < 24 && t->mi >= 0 && t->mi < 60 && t->s >= 0 && t->s <= 60;
}
static i64 days_of(int y, int m, int d) { // since 1970, proleptic Gregorian
    y -= m <= 2;
    i64 era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400), doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}
static void date_of(i64 days, int *y, int *m, int *d) {
    days += 719468;
    i64 era = (days >= 0 ? days : days - 146096) / 146097;
    int doe = (int)(days - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    *d = doy - (153 * mp + 2) / 5 + 1;
    *m = mp < 10 ? mp + 3 : mp - 9;
    *y = (int)(yoe + era * 400) + (*m <= 2);
}
static i64 to_utc(const Local *t, const char *zone, bool all_day) {
    if (all_day) return days_of(t->y, t->mo, t->d) * 86400;
    return zone_to_utc(zone, t->y, t->mo, t->d, t->h, t->mi, t->s);
}
static void stamp(char out[24], const int v[6]) {
    snprintf(out, 24, "%04u-%02u-%02uT%02u:%02u:%02u", (unsigned)v[0] % 10000, (unsigned)v[1] % 100, (unsigned)v[2] % 100, (unsigned)v[3] % 100,
             (unsigned)v[4] % 100, (unsigned)v[5] % 100);
}
static void write_local(char out[24], i64 t, const char *zone, bool all_day) {
    int v[6] = {0};
    if (all_day) date_of(t >= 0 ? t / 86400 : (t - 86399) / 86400, &v[0], &v[1], &v[2]);
    else zone_from_utc(zone, t, v);
    stamp(out, v);
}
// "P1DT2H", with weeks: days and the rest apart, as a day is not always 24 hours
static bool duration_parse(const char *s, i64 *days, i64 *secs) {
    *days = *secs = 0;
    if (!s) return false;
    int sign = *s == '-' ? -1 : 1;
    if (*s == '-' || *s == '+') s++;
    if (*s++ != 'P') return false;
    bool time = false;
    while (*s) {
        if (*s == 'T') { time = true; s++; continue; }
        i64 v = 0;
        if (*s < '0' || *s > '9') return false;
        for (; *s >= '0' && *s <= '9'; s++) v = MIN(v * 10 + (*s - '0'), 1000000000);
        if (*s == '.') while (*++s >= '0' && *s <= '9') {}
        switch (*s++) {
        case 'W': *days += v * 7; break;
        case 'D': *days += v; break;
        case 'H': *secs += v * 3600; break;
        case 'M': if (time) *secs += v * 60; else *days += v * 30; break;
        case 'S': *secs += v; break;
        default: return false;
        }
    }
    *days *= sign;
    *secs *= sign;
    return true;
}
static i64 add_duration(const Local *start, const char *zone, bool all_day, const char *dur) {
    i64 days, secs, at = to_utc(start, zone, all_day);
    if (!duration_parse(dur, &days, &secs)) return at;
    if (days) {
        Local t = *start;
        date_of(days_of(t.y, t.mo, t.d) + days, &t.y, &t.mo, &t.d);
        at = to_utc(&t, zone, all_day);
    }
    return at + secs;
}
static void write_duration(JW *w, const char *key, i64 secs, bool all_day) {
    char t[64];
    secs = MAX(secs, 0);
    if (all_day) snprintf(t, sizeof t, "P%lldD", (long long)MAX((secs + 43200) / 86400, 1));
    else {
        int n = snprintf(t, sizeof t, "PT");
        i64 h = secs / 3600, mi = secs / 60 % 60, s = secs % 60;
        if (h) n += snprintf(t + n, sizeof t - (size_t)n, "%lldH", (long long)h);
        if (mi) n += snprintf(t + n, sizeof t - (size_t)n, "%lldM", (long long)mi);
        if (s || (!h && !mi)) snprintf(t + n, sizeof t - (size_t)n, "%lldS", (long long)s);
    }
    jw_kstr(w, key, t);
}

// ── Repetition: RFC 5545's words ↔ JSCalendar's ─────────────────
static const struct { const char *ical, *js; } BY[] = {
    {"BYMONTH", "byMonth"}, {"BYMONTHDAY", "byMonthDay"}, {"BYYEARDAY", "byYearDay"}, {"BYWEEKNO", "byWeekNo"}, {"BYHOUR", "byHour"},
    {"BYMINUTE", "byMinute"}, {"BYSECOND", "bySecond"}, {"BYSETPOS", "bySetPosition"}};
static char *rule_from_json(const Json *r, const char *zone, bool all_day) {
    const char *freq = json_str(r, "frequency");
    if (!freq || strlen(freq) > 10) return NULL;
    Buf b = {0};
    buf_str(&b, "FREQ=");
    for (const char *c = freq; *c; c++) if (isalpha((u8)*c)) buf_ch(&b, (char)toupper((u8)*c));
    i64 every = json_int(r, "interval", 1), count = json_int(r, "count", 0);
    if (every > 1) buf_fmt(&b, ";INTERVAL=%lld", (long long)every);
    Local u;
    const char *until = json_str(r, "until");
    if (count > 0) buf_fmt(&b, ";COUNT=%lld", (long long)count);
    else if (until) {
        char full[32];
        snprintf(full, sizeof full, strlen(until) == 10 ? "%.10sT23:59:59" : "%.19s", until);
        if (local_parse(full, &u)) {
            if (all_day) buf_fmt(&b, ";UNTIL=%04d%02d%02d", u.y, u.mo, u.d);
            else {
                char iso[24];
                time_iso(iso, to_utc(&u, zone, false));
                buf_str(&b, ";UNTIL=");
                for (const char *c = iso; *c; c++) if (*c != '-' && *c != ':') buf_ch(&b, *c);
            }
        }
    }
    int n = 0;
    for (const Json *d = first(json_get(r, "byDay")); d; d = d->next) {
        const char *day = json_str(d, "day");
        if (!day || strlen(day) != 2 || !isalpha((u8)day[0]) || !isalpha((u8)day[1])) continue;
        i64 nth = json_int(d, "nthOfPeriod", 0);
        buf_str(&b, n++ ? "," : ";BYDAY=");
        if (nth) buf_fmt(&b, "%lld", (long long)nth);
        buf_fmt(&b, "%c%c", toupper((u8)day[0]), toupper((u8)day[1]));
    }
    for (int i = 0; i < COUNT(BY); i++) {
        n = 0;
        for (const Json *v = first(json_get(r, BY[i].js)); v; v = v->next) {
            long x = v->type == J_NUM ? (long)CLAMP(v->num, -400, 400) : v->type == J_STR ? atol(v->str) : 0; // months are strings
            if (n++) buf_ch(&b, ',');
            else buf_fmt(&b, ";%s=", BY[i].ical);
            buf_fmt(&b, "%ld", x);
        }
    }
    const char *wk = json_str(r, "firstDayOfWeek");
    if (wk && strlen(wk) == 2 && !str_ieq(wk, "mo") && isalpha((u8)wk[0]) && isalpha((u8)wk[1])) buf_fmt(&b, ";WKST=%c%c", toupper((u8)wk[0]), toupper((u8)wk[1]));
    return b.p;
}
static bool ical_time(const char *v, const char *zone, bool all_day, char out[24]) { // UNTIL → LocalDateTime
    Local t = {0};
    int n = sscanf(v, "%4d%2d%2dT%2d%2d%2d", &t.y, &t.mo, &t.d, &t.h, &t.mi, &t.s);
    if (n < 3) return false;
    if (n == 3 && !all_day) t.h = 23, t.mi = t.s = 59;
    if (n >= 5 && strchr(v, 'Z') && !all_day) write_local(out, (days_of(t.y, t.mo, t.d) * 86400) + t.h * 3600 + t.mi * 60 + t.s, zone, false);
    else stamp(out, (int[6]){t.y, t.mo, t.d, t.h, t.mi, t.s});
    return true;
}
// until: another end than the rule says, 0: none
static void rule_to_json(JW *w, const char *rule, const char *zone, bool all_day, i64 until) {
    char *copy = xstrdup(rule), at[24];
    if (str_istarts(rule, "RRULE:")) memmove(copy, copy + 6, strlen(copy + 6) + 1);
    jw_obj(w);
    jw_kstr(w, "@type", "RecurrenceRule");
    for (char *save = NULL, *p = strtok_r(copy, ";", &save); p; p = strtok_r(NULL, ";", &save)) {
        char *v = strchr(p, '=');
        if (!v) continue;
        *v++ = 0;
        char low[16] = "";
        for (int i = 0; v[i] && i < 15; i++) low[i] = (char)tolower((u8)v[i]), low[i + 1] = 0;
        if (str_ieq(p, "FREQ")) jw_kstr(w, "frequency", low);
        else if (str_ieq(p, "INTERVAL")) { if (atoi(v) > 1) jw_kint(w, "interval", atoi(v)); }
        else if (str_ieq(p, "COUNT")) { if (!until && atoi(v) > 0) jw_kint(w, "count", atoi(v)); }
        else if (str_ieq(p, "UNTIL")) { if (!until && ical_time(v, zone, all_day, at)) jw_kstr(w, "until", at); }
        else if (str_ieq(p, "WKST")) jw_kstr(w, "firstDayOfWeek", low);
        else if (str_ieq(p, "BYDAY")) {
            jw_key(w, "byDay");
            jw_arr(w);
            for (char *s2 = NULL, *d = strtok_r(v, ",", &s2); d; d = strtok_r(NULL, ",", &s2)) {
                char *day = d + strspn(d, "+-0123456789");
                if (strlen(day) != 2) continue;
                char two[3] = {(char)tolower((u8)day[0]), (char)tolower((u8)day[1]), 0};
                jw_obj(w);
                jw_kstr(w, "@type", "NDay");
                jw_kstr(w, "day", two);
                if (day != d && atoi(d)) jw_kint(w, "nthOfPeriod", atoi(d));
                jw_end_obj(w);
            }
            jw_end_arr(w);
        } else for (int i = 0; i < COUNT(BY); i++) {
            if (!str_ieq(p, BY[i].ical)) continue;
            jw_key(w, BY[i].js);
            jw_arr(w);
            for (char *s2 = NULL, *x = strtok_r(v, ",", &s2); x; x = strtok_r(NULL, ",", &s2)) {
                char month[16];
                snprintf(month, sizeof month, "%d", atoi(x));
                if (i == 0) jw_str(w, month); else jw_int(w, atoi(x));
            }
            jw_end_arr(w);
        }
    }
    if (until) { write_local(at, until, zone, all_day); jw_kstr(w, "until", at); }
    jw_end_obj(w);
    free(copy);
}

// ── Events ──────────────────────────────────────────────────────
static const char *const STATUS[] = {"needs-action", "accepted", "declined", "tentative"};
void event_clear(CalEvent *e) {
    char **all[] = {&e->uid, &e->title, &e->place, &e->notes, &e->url, &e->zone, &e->rrule};
    for (int i = 0; i < COUNT(all); i++) { free(*all[i]); *all[i] = NULL; }
    for (int i = 0; i < e->guests.n; i++) { free(e->guests.v[i].name); free(e->guests.v[i].email); }
    vec_free(&e->guests); vec_free(&e->alarms); vec_free(&e->exdates);
}
static const char *guest_address(const Json *p) {
    const char *a = json_str(p, "calendarAddress");
    if (!a) a = json_str(json_get(p, "sendTo"), "imip");
    if (!a) a = json_str(p, "email");
    return a ? mailto(a) : NULL;
}
bool jmap_event_from_json(const Json *j, CalEvent *e, bool (*mine)(const char *email, void *user), void *user) {
    Local start;
    if (!local_parse(json_str(j, "start"), &start)) return false;
    event_clear(e);
    const char *zone = json_str(j, "timeZone");
    e->all_day = json_bool(j, "showWithoutTime", false);
    set_line(&e->zone, e->all_day ? NULL : zone);
    set_line(&e->uid, json_str(j, "uid"));
    e->title = line(json_str(j, "title"));
    set(&e->notes, json_str(j, "description"));
    const Json *loc = first(json_get(j, "locations")), *online = first(json_get(j, "virtualLocations")), *link = first(json_get(j, "links"));
    set_line(&e->place, json_str(loc, "name") ? json_str(loc, "name") : json_str(loc, "description"));
    set_line(&e->url, json_str(online, "uri") ? json_str(online, "uri") : json_str(link, "href"));
    e->start = to_utc(&start, zone, e->all_day);
    e->end = add_duration(&start, zone, e->all_day, json_str(j, "duration"));
    if (e->all_day && e->end <= e->start) e->end = e->start + 86400;
    e->end = MAX(e->end, e->start);
    e->busy = !str_ieq(json_str(j, "freeBusyStatus"), "free");
    e->cancelled = str_ieq(json_str(j, "status"), "cancelled");
    e->recurrence = 0;
    e->my_status = 0;
    e->sequence = (int)CLAMP(json_int(j, "sequence", 0), 0, 1000000000);
    e->stamp = MAX(time_parse_iso(json_str(j, "updated") ? json_str(j, "updated") : ""), 0);
    if (e->stamp > time(NULL) + 86400) e->stamp = 0; // from a letter with a wrong clock: not believed, or nothing would ever be newer
    const Json *rule = json_get(j, "recurrenceRule");
    if (is_null(rule)) rule = first(json_get(j, "recurrenceRules"));
    if (rule) e->rrule = rule_from_json(rule, zone, e->all_day);
    for (const Json *o = first(json_get(j, "recurrenceOverrides")); o; o = o->next) {
        Local t;
        if (json_bool(o, "excluded", false) && local_parse(o->key, &t)) vec_push(&e->exdates, to_utc(&t, zone, e->all_day));
    }
    const char *organizer = json_str(j, "organizerCalendarAddress");
    if (!organizer) organizer = json_str(json_get(j, "replyTo"), "imip");
    organizer = organizer ? mailto(organizer) : NULL;
    for (const Json *p = first(json_get(j, "participants")); p; p = p->next) {
        const char *email = guest_address(p), *st = json_str(p, "participationStatus");
        const Json *roles = json_get(p, "roles");
        Guest g = {.name = line(json_str(p, "name")), .email = line(email), .optional = json_bool(roles, "optional", false)};
        g.organizer = json_bool(roles, "owner", false) || (organizer && str_ieq(organizer, email));
        for (int i = 0; i < COUNT(STATUS); i++) if (str_ieq(st, STATUS[i])) g.status = i;
        if (g.organizer && !st) g.status = 1;
        Guest *twin = NULL; // some servers list the organiser a second time
        for (int i = 0; email && i < e->guests.n && !twin; i++) if (str_ieq(e->guests.v[i].email, email)) twin = &e->guests.v[i];
        if (twin) {
            twin->organizer |= g.organizer;
            if (!twin->status) twin->status = g.status;
            free(g.name); free(g.email);
            continue;
        }
        if (email && !e->my_status && mine && mine(email, user)) e->my_status = g.status;
        vec_push(&e->guests, g);
    }
    for (const Json *a = first(json_get(j, "alerts")); a; a = a->next) {
        const Json *t = json_get(a, "trigger");
        i64 days, secs;
        if (duration_parse(json_str(t, "offset"), &days, &secs)) {
            i64 before = -(days * 86400 + secs);
            if (str_ieq(json_str(t, "relativeTo"), "end")) before -= e->end - e->start;
            vec_push(&e->alarms, (int)CLAMP(before / 60, -525600, 5256000));
        } else if (json_str(t, "when")) vec_push(&e->alarms, (int)CLAMP((e->start - time_parse_iso(json_str(t, "when"))) / 60, -525600, 5256000));
    }
    return true;
}

// An object with one property set by a path ("a/b"); shares what stays the same
static Json *patched(Arena *a, const Json *o, const char *path, const Json *value) {
    char part[700];
    size_t n = 0, k = 0;
    while (path[n] && path[n] != '/') { // "~1" is "/", "~0" is "~"
        char c = path[n++];
        if (c == '~' && (path[n] == '0' || path[n] == '1')) c = path[n++] == '1' ? '/' : '~';
        if (k < sizeof part - 1) part[k++] = c;
    }
    part[k] = 0;
    bool last = !path[n];
    Json *out = arena_alloc(a, sizeof *out);
    *out = (Json){.type = J_OBJ, .key = o ? o->key : NULL};
    Json **tail = &out->child;
    const Json *old = NULL;
    for (const Json *c = o && o->type == J_OBJ ? o->child : NULL; c; c = c->next) {
        if (!strcmp(c->key, part)) { old = c; continue; }
        *tail = arena_alloc(a, sizeof **tail);
        **tail = *c;
        (*tail)->next = NULL;
        tail = &(*tail)->next;
        out->len++;
    }
    if (last && is_null(value)) return out;
    Json *v = last ? arena_alloc(a, sizeof *v) : patched(a, old, path + n + 1, value);
    if (last) *v = *value;
    v->key = arena_strndup(a, part, k);
    v->next = NULL;
    *tail = v;
    out->len++;
    return out;
}
static char *path_of(Arena *a, const char *top, const char *key) { // "a/b", with a slash in b written as the paths want it
    Buf b = {0};
    buf_fmt(&b, "%s/", top);
    for (const char *c = key; *c; c++) { if (*c == '~') buf_str(&b, "~0"); else if (*c == '/') buf_str(&b, "~1"); else buf_ch(&b, *c); }
    char *s = arena_strndup(a, b.p, b.n);
    buf_free(&b);
    return s;
}
// CARD_PHOTO in the words of the card that is there: the photos it has go, and the new one takes the place of the one that is shown
Json *jmap_photo_patch(Arena *a, const Json *card, const Json *photo) {
    const Json *shown = jmap_card_photo(card), *media = json_get(card, "media");
    const char *kind = is_null(photo) && shown ? json_str(shown, "kind") : "photo", *into = !is_null(photo) && shown && str_eq(json_str(shown, "kind"), "photo") ? shown->key : NULL;
    for (const Json *f = first(media); f && !into && !is_null(photo); f = f->next) if (str_eq(json_str(f, "kind"), "photo")) into = f->key; // one that lies on the web, or cannot be read
    Json *out = arena_alloc(a, sizeof *out), **tail = &out->child;
    *out = (Json){.type = J_OBJ};
    if (!is_null(photo)) {
        *tail = arena_alloc(a, sizeof **tail);
        **tail = *photo;
        (*tail)->key = path_of(a, "media", into ? into : json_get(media, "photo") ? "fosta-photo" : "photo");
        (*tail)->next = NULL;
        tail = &(*tail)->next;
        out->len++;
    }
    for (const Json *f = first(media); f; f = f->next) {
        if (f->type != J_OBJ || !str_eq(json_str(f, "kind"), kind) || f->key == into) continue;
        *tail = arena_alloc(a, sizeof **tail);
        **tail = (Json){.type = J_NULL, .key = path_of(a, "media", f->key)};
        tail = &(*tail)->next;
        out->len++;
    }
    return out;
}
Json *jmap_json_patched(Arena *a, const Json *o, const Json *patch) {
    Json *out = arena_alloc(a, sizeof *out);
    *out = o ? *o : (Json){.type = J_OBJ};
    out->next = NULL;
    for (const Json *p = first(patch); p; p = p->next) {
        if (str_eq(p->key, CARD_PHOTO)) {
            for (const Json *x = first(jmap_photo_patch(a, out, p)); x; x = x->next) out = patched(a, out, x->key, x);
            continue;
        }
        int depth = 0;
        for (const char *c = p->key; *c; c++) depth += *c == '/';
        if (depth <= 16) out = patched(a, out, p->key, p);
    }
    return out;
}
int jmap_event_exceptions(Arena *a, const Json *j, Json ***out, const char ***ids) {
    const Json *all = json_get(j, "recurrenceOverrides");
    int n = 0;
    if (!all || all->type != J_OBJ || !all->len) return 0;
    *out = arena_alloc(a, (size_t)all->len * sizeof **out);
    *ids = arena_alloc(a, (size_t)all->len * sizeof **ids);
    for (const Json *o = all->child; o; o = o->next) {
        Local t;
        if (o->type != J_OBJ || json_bool(o, "excluded", false) || !local_parse(o->key, &t)) continue;
        static const char *const DROP[] = {"recurrenceRule", "recurrenceRules", "recurrenceOverrides", "excludedRecurrenceRules"};
        const Json *base = j;
        for (int i = 0; i < COUNT(DROP); i++) if (json_get(j, DROP[i])) base = patched(a, base, DROP[i], NULL);
        Json at = {.type = J_STR, .str = o->key, .len = (int)strlen(o->key)};
        base = patched(a, base, "start", &at);
        (*out)[n] = jmap_json_patched(a, base, o);
        (*ids)[n++] = o->key;
    }
    return n;
}
i64 jmap_event_occurrence(const Json *j, const char *id) {
    Local t;
    return local_parse(id, &t) ? to_utc(&t, json_str(j, "timeZone"), json_bool(j, "showWithoutTime", false)) : 0;
}

static void guests_to_json(JW *w, const CalEvent *e, bool day) { // day: one of a series, which cannot have an organiser of its own (Stalwart 1.3 refuses it)
    jw_key(w, "participants");
    if (!e->guests.n) { jw_null(w); if (!day) { jw_key(w, "organizerCalendarAddress"); jw_null(w); } return; }
    char to[400] = "";
    jw_obj(w);
    for (int i = 0; i < e->guests.n; i++) {
        const Guest *g = &e->guests.v[i];
        char key[24], address[400];
        snprintf(key, sizeof key, "p%d", i + 1);
        snprintf(address, sizeof address, "mailto:%.380s", g->email ? g->email : "");
        if (g->organizer && !*to) snprintf(to, sizeof to, "%s", address);
        jw_key(w, key);
        jw_obj(w);
        jw_kstr(w, "@type", "Participant");
        if (g->name && *g->name) jw_kstr(w, "name", g->name);
        jw_kstr(w, "calendarAddress", address);
        jw_key(w, "roles");
        jw_obj(w);
        if (g->organizer) jw_kbool(w, "owner", true);
        jw_kbool(w, "attendee", true);
        if (g->optional) jw_kbool(w, "optional", true);
        jw_end_obj(w);
        jw_kstr(w, "participationStatus", STATUS[g->organizer && !g->status ? 1 : CLAMP(g->status, 0, 3)]);
        if (!g->organizer) jw_kbool(w, "expectReply", true);
        jw_end_obj(w);
    }
    jw_end_obj(w);
    if (!day) jw_kstr(w, "organizerCalendarAddress", *to ? to : NULL);
}
static bool guests_same(const CalEvent *a, const CalEvent *b) {
    if (a->guests.n != b->guests.n) return false;
    for (int i = 0; i < a->guests.n; i++) {
        const Guest *x = &a->guests.v[i], *y = &b->guests.v[i];
        if (!str_ieq(x->email, y->email) || !str_eq(x->name, y->name) || x->status != y->status || x->optional != y->optional || x->organizer != y->organizer) return false;
    }
    return true;
}
static bool ints_same(const int *a, int an, const int *b, int bn) { return an == bn && (!an || !memcmp(a, b, (size_t)an * sizeof *a)); }
static const char *zone_name(const CalEvent *e) { return e->all_day ? NULL : e->zone && *e->zone ? e->zone : local_zone(); }

// What differs from `old`, as properties; old NULL: everything that is set
static bool same_text(const char *a, const char *b) { return str_eq(a ? a : "", b ? b : ""); } // a form gives back "" where there was nothing: no change, and no letter to the guests
static void event_properties(JW *w, const CalEvent *e, const CalEvent *old, bool day) {
    char t[24];
    const char *zone = zone_name(e);
    bool moved = !old || old->start != e->start || old->all_day != e->all_day || !str_eq(zone_name(old), zone);
    if (!old || !same_text(old->title, e->title)) jw_kstr(w, "title", e->title ? e->title : "");
    if (moved) { write_local(t, e->start, zone, e->all_day); jw_kstr(w, "start", t); }
    if (!old || old->all_day != e->all_day || !str_eq(zone_name(old), zone)) jw_kstr(w, "timeZone", zone);
    if (old ? old->all_day != e->all_day : e->all_day) jw_kbool(w, "showWithoutTime", e->all_day);
    if (!old || old->end - old->start != e->end - e->start || old->all_day != e->all_day) write_duration(w, "duration", e->end - e->start, e->all_day);
    if (old ? !same_text(old->notes, e->notes) : e->notes && *e->notes) jw_kstr(w, "description", e->notes ? e->notes : "");
    if (old ? !same_text(old->place, e->place) : e->place && *e->place) {
        jw_key(w, "locations");
        if (e->place && *e->place) { jw_obj(w); jw_key(w, "1"); jw_obj(w); jw_kstr(w, "@type", "Location"); jw_kstr(w, "name", e->place); jw_end_obj(w); jw_end_obj(w); }
        else jw_null(w);
    }
    if (old ? !same_text(old->url, e->url) : e->url && *e->url) {
        jw_key(w, "links");
        if (e->url && *e->url) { jw_obj(w); jw_key(w, "1"); jw_obj(w); jw_kstr(w, "@type", "Link"); jw_kstr(w, "href", e->url); jw_end_obj(w); jw_end_obj(w); }
        else jw_null(w);
    }
    if (old ? old->busy != e->busy : !e->busy) jw_kstr(w, "freeBusyStatus", e->busy ? "busy" : "free");
    if (old ? old->cancelled != e->cancelled : e->cancelled) jw_kstr(w, "status", e->cancelled ? "cancelled" : "confirmed");
    if (old ? !guests_same(old, e) : e->guests.n) guests_to_json(w, e, day);
    if (old ? !ints_same(old->alarms.v, old->alarms.n, e->alarms.v, e->alarms.n) : e->alarms.n) {
        jw_key(w, "alerts");
        if (!e->alarms.n) jw_null(w);
        else {
            jw_obj(w);
            for (int i = 0; i < e->alarms.n; i++) {
                char off[32], id[12];
                int m = e->alarms.v[i];
                snprintf(id, sizeof id, "%d", i + 1);
                snprintf(off, sizeof off, "%sPT%dM", m > 0 ? "-" : "", abs(m));
                jw_key(w, id);
                jw_obj(w);
                jw_kstr(w, "@type", "Alert");
                jw_key(w, "trigger");
                jw_obj(w); jw_kstr(w, "@type", "OffsetTrigger"); jw_kstr(w, "offset", off); jw_end_obj(w);
                jw_kstr(w, "action", "display");
                jw_end_obj(w);
            }
            jw_end_obj(w);
        }
    }
}
static bool has_time(const CalEvent *e, i64 t) {
    for (int i = 0; i < e->exdates.n; i++) if (e->exdates.v[i] == t) return true;
    return false;
}
static void excluded(JW *w) { jw_obj(w); jw_kbool(w, "excluded", true); jw_end_obj(w); }
char *event_to_json(const CalEvent *e, const CalEvent *old, const char *calendar) {
    JW w = {0};
    char t[24], key[64];
    const char *zone = zone_name(e);
    jw_obj(&w);
    if (!old) {
        // The server sends no invitation, and forgets changed occurrences, when there is no uid
        jw_kstr(&w, "@type", "Event");
        u8 r[12];
        random_bytes(r, sizeof r);
        for (int i = 0; i < 12; i++) snprintf(key + 2 * i, 3, "%02x", r[i]);
        jw_kstr(&w, "uid", e->uid && *e->uid ? e->uid : key);
    }
    if (calendar) { jw_key(&w, "calendarIds"); jw_obj(&w); jw_kbool(&w, calendar, true); jw_end_obj(&w); }
    event_properties(&w, e, old, false);
    if (old ? !same_text(old->rrule, e->rrule) : e->rrule && *e->rrule) {
        jw_key(&w, "recurrenceRule");
        if (e->rrule && *e->rrule) rule_to_json(&w, e->rrule, zone, e->all_day, 0); else jw_null(&w);
    }
    if (!old && e->exdates.n) {
        jw_key(&w, "recurrenceOverrides");
        jw_obj(&w);
        for (int i = 0; i < e->exdates.n; i++) { write_local(t, e->exdates.v[i], zone, e->all_day); jw_key(&w, t); excluded(&w); }
        jw_end_obj(&w);
    }
    for (int i = 0; old && i < e->exdates.n; i++) {
        if (has_time(old, e->exdates.v[i])) continue;
        write_local(t, e->exdates.v[i], zone, e->all_day);
        snprintf(key, sizeof key, "recurrenceOverrides/%s", t);
        jw_key(&w, key);
        excluded(&w);
    }
    for (int i = 0; old && i < old->exdates.n; i++) {
        if (has_time(e, old->exdates.v[i])) continue;
        write_local(t, old->exdates.v[i], zone, e->all_day);
        snprintf(key, sizeof key, "recurrenceOverrides/%s", t);
        jw_key(&w, key);
        jw_null(&w);
    }
    jw_end_obj(&w);
    return w.b.p;
}
char *event_exception_json(const CalEvent *master, i64 occurrence, const CalEvent *x) {
    JW w = {0};
    char t[24], key[64];
    write_local(t, occurrence, zone_name(master), master->all_day);
    snprintf(key, sizeof key, "recurrenceOverrides/%s", t);
    jw_obj(&w);
    jw_key(&w, key);
    if (!x) excluded(&w);
    else {
        CalEvent plain = *master; // what this occurrence would be without the exception
        plain.end = occurrence + (master->end - master->start);
        plain.start = occurrence;
        jw_obj(&w);
        event_properties(&w, x, &plain, true);
        jw_end_obj(&w);
    }
    jw_end_obj(&w);
    return w.b.p;
}
char *event_until_json(const CalEvent *master, i64 occurrence) {
    JW w = {0};
    jw_obj(&w);
    jw_key(&w, "recurrenceRule");
    if (master->rrule && *master->rrule) rule_to_json(&w, master->rrule, zone_name(master), master->all_day, occurrence - (master->all_day ? 86400 : 1));
    else jw_null(&w);
    jw_end_obj(&w);
    return w.b.p;
}
char *event_answer_json(int status, const char *comment) {
    JW w = {0};
    jw_obj(&w);
    jw_kstr(&w, "participationStatus", STATUS[CLAMP(status, 0, 3)]);
    if (comment && *comment) jw_kstr(&w, "participationComment", comment);
    jw_end_obj(&w);
    return w.b.p;
}
// JSCalendar before its revision: a list of rules, and guests found by "sendTo"
void jmap_event_old_style(Arena *a, const Json *j, JW *w) {
    jw_obj(w);
    for (const Json *p = first(j); p; p = p->next) {
        Buf b = {0};
        if (str_eq(p->key, "recurrenceRule")) {
            jw_key(w, "recurrenceRules");
            if (is_null(p)) { jw_null(w); continue; }
            jw_arr(w);
            json_write(p, &b);
            jw_raw(w, b.p);
            jw_end_arr(w);
        } else if (str_eq(p->key, "organizerCalendarAddress")) {
            jw_key(w, "replyTo");
            if (is_null(p)) { jw_null(w); continue; }
            jw_obj(w);
            jw_kstr(w, "imip", p->str);
            jw_end_obj(w);
        } else if (str_eq(p->key, "participants") && p->type == J_OBJ) {
            jw_key(w, "participants");
            jw_obj(w);
            for (const Json *g = p->child; g; g = g->next) {
                const char *at = json_str(g, "calendarAddress");
                Json *plain = patched(a, g, "calendarAddress", NULL), *to = NULL;
                if (at) {
                    Json v = {.type = J_STR, .str = at, .len = (int)strlen(at)};
                    to = patched(a, plain, "sendTo/imip", &v);
                    v.str = mailto(at); v.len = (int)strlen(v.str);
                    to = patched(a, to, "email", &v);
                }
                b.n = 0;
                json_write(to ? to : plain, &b);
                jw_key(w, g->key);
                jw_raw(w, b.p);
            }
            jw_end_obj(w);
        } else {
            json_write(p, &b);
            jw_key(w, p->key);
            jw_raw(w, b.p);
        }
        buf_free(&b);
    }
    jw_end_obj(w);
}

// ── Calendars ───────────────────────────────────────────────────
static u32 color_from(const char *s) { // "#RRGGBB"
    if (!s || *s != '#' || strspn(s + 1, "0123456789abcdefABCDEF") < 6) return 0;
    return 0xFF000000 | (u32)strtoul((char[7]){s[1], s[2], s[3], s[4], s[5], s[6], 0}, NULL, 16);
}
void jmap_calendar_from_json(const Json *j, Calendar *c) {
    free(c->name);
    c->name = line(json_str(j, "name"));
    u32 color = color_from(json_str(j, "color"));
    static const u32 INKS[] = {0xFF2C5F93, 0xFF23806B, 0xFFC8385A, 0xFFB9791F, 0xFF7B4A8E, 0xFF5E7A32};
    if (color) c->color = color;
    else if (!c->color) c->color = INKS[(u32)hash_str(json_str(j, "id")) % COUNT(INKS)];
    c->visible = json_bool(j, "isVisible", true);
    c->is_default = json_bool(j, "isDefault", false);
    const Json *r = json_get(j, "myRights");
    c->may_share = json_bool(r, "mayShare", false);
    c->readonly = r && !json_bool(r, "mayWriteAll", false) && !json_bool(r, "mayWriteOwn", false) && !json_bool(r, "mayAddItems", false);
}
char *calendar_to_json(const Calendar *c, const Calendar *old) {
    JW w = {0};
    char color[12];
    snprintf(color, sizeof color, "#%06X", c->color & 0xFFFFFF);
    jw_obj(&w);
    if (!old || !str_eq(old->name, c->name)) jw_kstr(&w, "name", c->name ? c->name : "");
    if (!old || old->color != c->color) jw_kstr(&w, "color", color);
    if (old && old->visible != c->visible) jw_kbool(&w, "isVisible", c->visible);
    jw_end_obj(&w);
    return w.b.p;
}

// ── Contacts ────────────────────────────────────────────────────
void contact_clear(Contact *c) {
    char **all[] = {&c->name, &c->company, &c->title, &c->nickname, &c->notes};
    for (int i = 0; i < COUNT(all); i++) { free(*all[i]); *all[i] = NULL; }
    for (int k = 0; k < 4; k++) {
        typeof(c->emails) *f = (void *[]){&c->emails, &c->phones, &c->addresses, &c->links}[k];
        for (int i = 0; i < f->n; i++) { free(f->v[i].label); free(f->v[i].value); }
        vec_free(f);
    }
    vec_free(&c->members);
}
static char *field_label(const Json *f) {
    const char *l = json_str(f, "label");
    if (l && *l) return line(l);
    const Json *ctx = json_get(f, "contexts"), *kind = json_get(f, "features");
    if (json_bool(kind, "mobile", false) || json_bool(kind, "cell", false)) return xstrdup("mobile");
    if (json_bool(kind, "fax", false)) return xstrdup("fax");
    if (json_bool(ctx, "work", false)) return xstrdup("work");
    if (json_bool(ctx, "private", false)) return xstrdup("home");
    return xstrdup("");
}
static char *join_components(const Json *list, const char *sep) { // of a name or an address
    Buf b = {0};
    bool stuck = false; // a separator of its own came last
    for (const Json *c = first(list); c; c = c->next) {
        const char *v = json_str(c, "value"), *kind = json_str(c, "kind");
        if (!v) continue;
        bool own = str_eq(kind, "separator");
        if (b.n && !own && !stuck) buf_str(&b, sep);
        buf_str(&b, v);
        stuck = own;
    }
    return b.p;
}
static const char *data_of(const Json *file) {
    const char *uri = json_str(file, "uri"), *b64 = str_istarts(uri, "data:") ? strstr(uri, ";base64,") : NULL;
    return b64 ? b64 + 8 : NULL;
}
const Json *jmap_card_photo(const Json *card) {
    for (int logo = 0; logo < 2; logo++)
        for (const Json *f = first(json_get(card, "media")); f; f = f->next)
            if (f->type == J_OBJ && str_eq(json_str(f, "kind"), logo ? "logo" : "photo") && (json_str(f, "blobId") || data_of(f))) return f;
    return NULL;
}
bool jmap_photo_src(const Json *card, char out[JMAP_SRC]) {
    const Json *f = jmap_card_photo(card);
    const char *data = data_of(f), *blob = json_str(f, "blobId");
    *out = 0;
    if (blob && strlen(blob) < JMAP_SRC) snprintf(out, JMAP_SRC, "%s", blob);
    else if (data) snprintf(out, JMAP_SRC, "data:%016llx", (unsigned long long)hash_str(data));
    return *out;
}
void jmap_contact_from_json(const Json *j, Contact *c, ContactPhoto *photo) {
    contact_clear(c);
    const Json *name = json_get(j, "name"), *org = first(json_get(j, "organizations")), *f;
    const char *full = json_str(name, "full");
    c->name = str_line(full && *full ? xstrdup(full) : join_components(json_get(name, "components"), json_str(name, "defaultSeparator") ? json_str(name, "defaultSeparator") : " "));
    set_line(&c->company, json_str(org, "name"));
    set_line(&c->title, json_str(first(json_get(j, "titles")), "name"));
    set_line(&c->nickname, json_str(first(json_get(j, "nicknames")), "name"));
    set(&c->notes, json_str(first(json_get(j, "notes")), "note"));
    for (f = first(json_get(j, "emails")); f; f = f->next)
        if (json_str(f, "address")) vec_push(&c->emails, ((Field){field_label(f), line(json_str(f, "address"))}));
    for (f = first(json_get(j, "phones")); f; f = f->next)
        if (json_str(f, "number")) vec_push(&c->phones, ((Field){field_label(f), line(str_istarts(json_str(f, "number"), "tel:") ? json_str(f, "number") + 4 : json_str(f, "number"))}));
    for (f = first(json_get(j, "addresses")); f; f = f->next) {
        const char *whole = json_str(f, "full");
        char *v = whole && *whole ? xstrdup(whole) : join_components(json_get(f, "components"), ", ");
        if (v) vec_push(&c->addresses, ((Field){field_label(f), v}));
    }
    for (int k = 0; k < 2; k++)
        for (f = first(json_get(j, k ? "onlineServices" : "links")); f; f = f->next)
            if (json_str(f, "uri")) vec_push(&c->links, ((Field){k && json_str(f, "service") ? line(json_str(f, "service")) : field_label(f), line(json_str(f, "uri"))}));
    if (!c->name || !*c->name) { // somebody has to be called something
        const char *s = c->company ? c->company : c->nickname ? c->nickname : c->emails.n ? c->emails.v[0].value : "";
        free(c->name);
        c->name = xstrdup(s);
    }
    c->birthday = 0;
    for (f = first(json_get(j, "anniversaries")); f; f = f->next) {
        const Json *d = json_get(f, "date");
        if (!str_eq(json_str(f, "kind"), "birth")) continue;
        i64 y = json_int(d, "year", 0), mo = json_int(d, "month", 0), day = json_int(d, "day", 0);
        const char *utc = json_str(d, "utc");
        int v[3];
        if (utc && sscanf(utc, "%4d-%2d-%2d", &v[0], &v[1], &v[2]) == 3) y = v[0], mo = v[1], day = v[2];
        if (mo >= 1 && mo <= 12 && day >= 1 && day <= 31) c->birthday = (int)(CLAMP(y, 0, 9999) * 10000 + mo * 100 + day);
    }
    c->is_group = str_eq(json_str(j, "kind"), "group");
    c->favorite = json_bool(json_get(j, "keywords"), "favorite", false);
    f = jmap_card_photo(j);
    *photo = (ContactPhoto){.data = data_of(f), .blob = json_str(f, "blobId")};
    c->photo_there = photo->data || photo->blob;
}
const char *picture_type(const void *p, size_t n) {
    static const struct { const char *begin; u8 len; const char *type; } KNOWN[] = {{"\xFF\xD8\xFF", 3, "image/jpeg"}, {"\x89PNG", 4, "image/png"}, {"GIF8", 4, "image/gif"}};
    for (int i = 0; i < COUNT(KNOWN); i++) if (n > KNOWN[i].len && !memcmp(p, KNOWN[i].begin, KNOWN[i].len)) return KNOWN[i].type;
    return n > 12 && !memcmp(p, "RIFF", 4) && !memcmp((const char *)p + 8, "WEBP", 4) ? "image/webp" : NULL;
}
char *contact_photo_json(char *json, bool made, const Buf *file) {
    size_t n = strlen(json);
    const char *type = file ? picture_type(file->p, file->n) : NULL;
    if (!n || json[n - 1] != '}' || (made && !type)) return json;
    Buf b = {0};
    buf_add(&b, json, n - 1);
    if (n > 2) buf_ch(&b, ',');
    buf_str(&b, made ? "\"media\":{\"photo\":" : "\"" CARD_PHOTO "\":");
    if (!type) buf_str(&b, "null");
    else {
        buf_fmt(&b, "{\"@type\":\"Media\",\"kind\":\"photo\",\"mediaType\":\"%s\",\"uri\":\"data:%s;base64,", type, type);
        base64_encode(file->p, file->n, false, &b);
        buf_str(&b, "\"}");
    }
    buf_str(&b, made ? "}}" : "}");
    free(json);
    return b.p;
}
static void write_fields(JW *w, const char *key, const char *value, const char *type, const Field *f, int n) {
    jw_key(w, key);
    if (!n) { jw_null(w); return; }
    jw_obj(w);
    for (int i = 0; i < n; i++) {
        char id[12];
        const char *l = f[i].label;
        snprintf(id, sizeof id, "%d", i + 1);
        jw_key(w, id);
        jw_obj(w);
        jw_kstr(w, "@type", type);
        jw_kstr(w, value, f[i].value ? f[i].value : "");
        bool phone = str_eq(type, "Phone");
        if (str_ieq(l, "work") || str_ieq(l, "home")) {
            jw_key(w, "contexts"); jw_obj(w); jw_kbool(w, str_ieq(l, "work") ? "work" : "private", true); jw_end_obj(w);
        } else if (phone && (str_ieq(l, "mobile") || str_ieq(l, "fax"))) {
            jw_key(w, "features"); jw_obj(w); jw_kbool(w, str_ieq(l, "fax") ? "fax" : "mobile", true); jw_end_obj(w);
        } else if (l && *l) jw_kstr(w, "label", l);
        jw_end_obj(w);
    }
    jw_end_obj(w);
}
static bool fields_same(const Field *a, int an, const Field *b, int bn) {
    if (an != bn) return false;
    for (int i = 0; i < an; i++) if (!str_eq(a[i].label, b[i].label) || !str_eq(a[i].value, b[i].value)) return false;
    return true;
}
static void one_entry(JW *w, const char *key, const char *type, const char *prop, const char *v) { // {"1": {prop: v}}
    jw_key(w, key);
    if (!v || !*v) { jw_null(w); return; }
    jw_obj(w); jw_key(w, "1"); jw_obj(w); jw_kstr(w, "@type", type); jw_kstr(w, prop, v); jw_end_obj(w); jw_end_obj(w);
}
char *contact_to_json(const Contact *c, const Contact *old, const char *(*member)(int id)) {
    static const struct { const char *key, *type, *prop; size_t at; } ONES[] = {
        {"organizations", "Organization", "name", offsetof(Contact, company)}, {"titles", "Title", "name", offsetof(Contact, title)},
        {"nicknames", "Nickname", "name", offsetof(Contact, nickname)}, {"notes", "Note", "note", offsetof(Contact, notes)}};
    static const struct { const char *key, *type, *prop; size_t at; } LISTS[] = {
        {"emails", "EmailAddress", "address", offsetof(Contact, emails)}, {"phones", "Phone", "number", offsetof(Contact, phones)},
        {"addresses", "Address", "full", offsetof(Contact, addresses)}, {"links", "Link", "uri", offsetof(Contact, links)}};
    typedef typeof(c->emails) Fields;
    JW w = {0};
    jw_obj(&w);
    if (!old) {
        u8 r[16];
        char uid[48];
        random_bytes(r, sizeof r);
        r[6] = (u8)((r[6] & 15) | 0x40);
        r[8] = (u8)((r[8] & 63) | 0x80);
        snprintf(uid, sizeof uid, "urn:uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7],
                 r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
        jw_kstr(&w, "@type", "Card");
        jw_kstr(&w, "version", "1.0");
        jw_kstr(&w, "uid", uid);
        if (c->is_group) jw_kstr(&w, "kind", "group");
    }
    if (!old || !str_eq(old->name, c->name)) { jw_key(&w, "name"); jw_obj(&w); jw_kstr(&w, "full", c->name ? c->name : ""); jw_end_obj(&w); }
    for (int i = 0; i < COUNT(ONES); i++) {
        const char *v = *(char *const *)((const char *)c + ONES[i].at), *o = old ? *(char *const *)((const char *)old + ONES[i].at) : NULL;
        if (!str_eq(v, o)) one_entry(&w, ONES[i].key, ONES[i].type, ONES[i].prop, v);
    }
    for (int i = 0; i < COUNT(LISTS); i++) {
        const Fields *v = (const Fields *)((const char *)c + LISTS[i].at), none = {0}, *o = old ? (const Fields *)((const char *)old + LISTS[i].at) : &none;
        if (!fields_same(v->v, v->n, o->v, o->n)) write_fields(&w, LISTS[i].key, LISTS[i].prop, LISTS[i].type, v->v, v->n);
    }
    if (old ? old->birthday != c->birthday : c->birthday) {
        jw_key(&w, "anniversaries");
        if (!c->birthday) jw_null(&w);
        else {
            jw_obj(&w); jw_key(&w, "1"); jw_obj(&w);
            jw_kstr(&w, "@type", "Anniversary"); jw_kstr(&w, "kind", "birth");
            jw_key(&w, "date"); jw_obj(&w); jw_kstr(&w, "@type", "PartialDate");
            if (c->birthday >= 10000) jw_kint(&w, "year", c->birthday / 10000);
            jw_kint(&w, "month", c->birthday / 100 % 100); jw_kint(&w, "day", c->birthday % 100);
            jw_end_obj(&w); jw_end_obj(&w); jw_end_obj(&w);
        }
    }
    if (old ? old->favorite != c->favorite : c->favorite) {
        jw_key(&w, "keywords");
        if (c->favorite) { jw_obj(&w); jw_kbool(&w, "favorite", true); jw_end_obj(&w); } else jw_null(&w);
    }
    if (c->is_group && member && (!old || !ints_same(old->members.v, old->members.n, c->members.v, c->members.n))) {
        jw_key(&w, "members"); // the engine puts the uids in place of the ids
        jw_obj(&w);
        for (int i = 0; i < c->members.n; i++) { const char *id = member(c->members.v[i]); if (id) jw_kbool(&w, id, true); }
        jw_end_obj(&w);
    }
    jw_end_obj(&w);
    return w.b.p;
}

// ── Days as people type them in a search ────────────────────────
static i64 day_start(int y, int mo, int d) {
    struct tm t = {.tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_isdst = -1};
    return (i64)mktime(&t);
}
bool search_day(const char *s, i64 now, i64 *from, i64 *to) {
    time_t at = (time_t)now;
    struct tm t;
    localtime_r(&at, &t);
    int y = t.tm_year + 1900, mo = t.tm_mon + 1, d = t.tm_mday, a, b, c, n = 0;
    int months = 0, years = 0; // how long it is, if not a day
    bool dated = true;
    char unit;
    if (str_ieq(s, "today")) {}
    else if (str_ieq(s, "yesterday")) d--, dated = false;
    else if ((sscanf(s, "%4d-%2d-%2d%n", &a, &b, &c, &n) == 3 || sscanf(s, "%4d/%2d/%2d%n", &a, &b, &c, &n) == 3) && !s[n]) { y = a; mo = b; d = c; }
    else if (sscanf(s, "%2d.%2d.%4d%n", &a, &b, &c, &n) == 3 && !s[n] && c > 1900) { y = c; mo = b; d = a; }
    else if (sscanf(s, "%4d-%2d%n", &a, &b, &n) == 2 && !s[n]) { y = a; mo = b; d = 1; months = 1; }
    else if (sscanf(s, "%4d%n", &a, &n) == 1 && !s[n] && a > 1900) { y = a; mo = d = 1; years = 1; }
    else if (sscanf(s, "%4d%c%n", &a, &unit, &n) == 2 && !s[n] && a >= 0 && strchr("dwmyDWMY", unit)) {
        unit = (char)tolower((u8)unit);
        if (unit == 'd') d -= a; else if (unit == 'w') d -= 7 * a; else if (unit == 'm') mo -= a; else y -= a;
        dated = false;
    } else return false;
    if (y < 1900 || y > 9999 || (dated && (mo < 1 || mo > 12 || d < 1 || d > 31))) return false;
    *from = day_start(y, mo, d);
    *to = day_start(y + years, mo + months, d + !(years || months));
    return true;
}

// ── To another account ──────────────────────────────────────────
static void days_moved(Arena *a, Json *o, const Json *now, i64 shift, bool series) { // the changed days; the deleted ones are in the patch
    for (Json **x = &o->child; *x; x = &(*x)->next) {
        if (!str_eq((*x)->key, "recurrenceOverrides")) continue;
        for (Json **d = (*x)->type == J_OBJ ? &(*x)->child : NULL; d && *d;) {
            if (!series || (*d)->type != J_OBJ || json_bool(*d, "excluded", false)) { *d = (*d)->next; (*x)->len--; continue; }
            if (shift) {
                char t[24];
                bool all_day = json_bool(now, "showWithoutTime", false);
                write_local(t, jmap_event_occurrence(o, (*d)->key) + shift, json_str(now, "timeZone"), all_day);
                (*d)->key = arena_strndup(a, t, strlen(t));
            }
            d = &(*d)->next;
        }
        if (!(*x)->len) { *x = (*x)->next; o->len--; }
        return;
    }
}
char *object_moved_json(const char *raw, const char *patch, i64 shift, bool series) {
    static const char *const THEIRS[] = {"id", "baseEventId", "calendarIds", "addressBookIds", "blobId", "created", "updated", "isDraft", "isOrigin", "utcStart", "utcEnd", "myRights"};
    if (!raw) return xstrdup(patch);
    Arena a = {0};
    Json *o = json_parse(&a, raw, strlen(raw));
    const Json *p = json_parse(&a, patch, strlen(patch));
    if (!o || o->type != J_OBJ || !p) { arena_free(&a); return xstrdup(patch); }
    for (Json **x = &o->child; *x;) {
        bool drop = false;
        for (int i = 0; i < COUNT(THEIRS) && !drop; i++) drop = str_eq((*x)->key, THEIRS[i]);
        if (drop) { *x = (*x)->next; o->len--; } else x = &(*x)->next;
    }
    days_moved(&a, o, jmap_json_patched(&a, o, p), shift, series);
    Buf b = {0};
    json_write(jmap_json_patched(&a, o, p), &b);
    arena_free(&a);
    return b.p;
}
char *object_patched_json(const char *on, const char *patch) {
    Arena a = {0};
    Buf b = {0};
    json_write(jmap_json_patched(&a, json_parse(&a, on, strlen(on)), json_parse(&a, patch, strlen(patch))), &b);
    arena_free(&a);
    return b.p;
}
static bool path_under(const char *path, const char *top) { size_t n = strlen(top); return !strncmp(path, top, n) && path[n] == '/'; }
char *patches_joined_json(const char *before, const char *then) {
    Arena arena = {0};
    const Json *a = json_parse(&arena, before, strlen(before)), *b = json_parse(&arena, then, strlen(then));
    bool can = a && b && a->type == J_OBJ && b->type == J_OBJ;
    JW w = {0};
    jw_obj(&w);
    for (int pass = 0; can && pass < 2; pass++)
        for (const Json *p = (pass ? b : a)->child; can && p; p = p->next) {
            bool gone = false;
            for (const Json *q = b->child; !pass && q; q = q->next) {
                gone |= str_eq(p->key, q->key) || path_under(p->key, q->key);
                can &= !path_under(q->key, p->key); // it reaches into what the first sets
            }
            if (gone) continue;
            Buf v = {0};
            json_write(p, &v);
            jw_key(&w, p->key); jw_raw(&w, v.p);
            buf_free(&v);
        }
    jw_end_obj(&w);
    arena_free(&arena);
    if (!can) { buf_free(&w.b); return NULL; }
    return w.b.p;
}
char *exception_within_json(const char *whole, const char *on) {
    Arena a = {0};
    const Json *w = json_parse(&a, whole, strlen(whole)), *day = first(w), *o = on ? json_parse(&a, on, strlen(on)) : NULL;
    const char *rid = day && day->key && str_starts(day->key, "recurrenceOverrides/") ? day->key + strlen("recurrenceOverrides/") : NULL;
    const Json *there = rid ? json_get(json_get(o, "recurrenceOverrides"), rid) : NULL;
    if (!there || there->type != J_OBJ || json_bool(there, "excluded", false) || day->type != J_OBJ) { arena_free(&a); return NULL; }
    JW out = {0};
    jw_obj(&out);
    for (const Json *p = day->child; p; p = p->next) {
        Buf key = {0}, v = {0};
        buf_fmt(&key, "%s/%s", day->key, p->key);
        json_write(p, &v);
        jw_key(&out, key.p); jw_raw(&out, v.p);
        buf_free(&key); buf_free(&v);
    }
    jw_end_obj(&out);
    arena_free(&a);
    return out.b.p;
}
