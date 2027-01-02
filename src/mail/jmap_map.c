// JMAP objects ↔ the model's structs: RFC 8621 (mail), JSCalendar (RFC 8984 and
// its revision), JSContact (RFC 9553). No network, no state.
#include "mail/draft_json.h"
#include "mail/jmap.h"
#include "crypto/crypto.h"
#include "draw/image.h"
#include "pim/mime_code.h"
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
extern __typeof(engine_store) engine_store __attribute__((weak)); // single tests go without
void op_id(Op *o, char ***list, int *n, int account, const char *jid) {
    if (account != o->account) o->foreign = true;
    o->whose++;
    if (!*o->store && *jid != '#' && engine_store) snprintf(o->store, sizeof o->store, "%s", engine_store(account));
    op_word(o, list, n, jid);
}
void op_moves(Op *o, int account, const char *jid) {
    o->from = account; free(o->from_jid); o->from_jid = xstrdup(jid);
    if (engine_store) snprintf(o->from_store, sizeof o->from_store, "%s", engine_store(account));
}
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
static const Json *members(const Json *o) { return o && o->type == J_OBJ ? o->child : NULL; } // what has names: a server may send a list where that belongs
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
static bool is_shared(const Json *j, bool before) { // with anybody. Not every answer says so: then it is as it was
    const Json *with = json_get(j, "shareWith");
    return with ? with->type == J_OBJ && with->len > 0 : json_bool(j, SHARED_MARK, before);
}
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
    b->may_share = json_bool(r, "mayShare", false);
    b->shared = is_shared(j, b->shared);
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
bool jmap_body_cut(const Json *email) { // the server has not given all of what is shown
    static const char *const bodies[] = {"htmlBody", "textBody"};
    for (int i = 0; i < 2; i++) for (const Json *p = first(json_get(email, bodies[i])); p; p = p->next) {
        const char *id = json_str(p, "partId");
        if (id && json_bool(json_get(json_get(email, "bodyValues"), id), "isTruncated", false)) return true;
    }
    return false;
}
// OutFile.mark, as a letter of ours says it: every file has it as its Content-ID, "<mark>@file.fosta", for that is what all servers give back. NULL: it says none
// A Content-ID as it is meant: the server gives it with "<" and ">" around it, or without. Everything else belongs to it, and where two are compared, here alone, it is the whole of both
const char *jmap_cid(const char *s, size_t *n) {
    *n = s ? strlen(s) : 0;
    if (*n > 1 && *s == '<' && s[*n - 1] == '>') s++, *n -= 2;
    return s;
}
bool jmap_cid_same(const char *a, const char *b) { size_t n, m; a = jmap_cid(a, &n), b = jmap_cid(b, &m); return n && n == m && !memcmp(a, b, n); }
const char *jmap_part_mark(const char *cid) {
    size_t n;
    cid = jmap_cid(cid, &n);
    return n == FILE_MARK + strlen(FILE_CID) && draft_mark_good(cid, FILE_MARK) && !memcmp(cid + FILE_MARK, FILE_CID, strlen(FILE_CID)) ? cid : NULL;
}
static void add_file(Email *e, const Json *p, bool in_body) {
    const char *cid = json_str(p, "cid"), *blob = json_str(p, "blobId"), *type = json_str(p, "type"), *d = json_str(p, "disposition");
    if (!blob) return;
    size_t cn;
    const char *mark = jmap_part_mark(cid);
    cid = jmap_cid(cid, &cn);
    if (mark) cn = 0; // it is no picture that a text shows by that name
    vec_push(&e->files, ((Attachment){.mark = mark ? xstrndup(mark, FILE_MARK) : NULL, .part = xstrdup(json_str(p, "partId")), .blob = xstrdup(blob), .name = line(json_str(p, "name")),
             .type = line(type ? type : "application/octet-stream"), .cid = cn ? xstrndup(cid, cn) : NULL, .size = (u64)MAX(json_int(p, "size", 0), 0),
             .inline_ = in_body || (cn && !str_ieq(d, "attachment"))}));
    if (type && str_ieq(type, "text/calendar")) mime_method(json_str(p, "header:Content-Type"), e->files.v[e->files.n - 1].method);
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
        e->judged |= (m == 3 && str_istarts(item, "spf")) || (m == 4 && str_istarts(item, "dkim")) || (m == 5 && str_istarts(item, "dmarc"));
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
        free(f->part); free(f->blob); free(f->name); free(f->type); free(f->cid); free(f->mark);
    }
    vec_free(&e->files);
}
static bool says_flowed(const char *ct) { const char *f = str_ifind(ct, "format="); return f && str_istarts(f + 7 + (f[7] == '"'), "flowed"); }
static bool says_delsp(const char *ct) { const char *f = str_ifind(ct, "delsp="); return f && str_istarts(f + 6 + (f[6] == '"'), "yes"); }
void jmap_body_from_json(const Json *j, Email *e) {
    email_clear_body(e);
    e->spf = e->dkim = e->dmarc = 0, e->judged = false;
    e->cut = jmap_body_cut(j);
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
    bool any_text = false, any_page = false;
    for (const Json *p = first(json_get(j, "textBody")); p; p = p->next) {
        const bool page = str_ieq(json_str(p, "type"), "text/html");
        any_page |= page, any_text |= !page && part_value(j, p);
    }
    for (const Json *p = first(json_get(j, "textBody")); p; p = p->next) {
        const char *type = json_str(p, "type"), *v = part_value(j, p), *ct = json_str(p, "header:Content-Type");
        if (v && !str_ieq(type, "text/html") && str_istarts(type, "text/")) {
            if (text.n && text.p[text.n - 1] != '\n') buf_ch(&text, '\n');
            Buf t = {0};
            buf_str(&t, v);
            const bool flowed = says_flowed(ct);
            if (flowed && says_delsp(ct)) mime_join_delsp(&t);
            buf_str(&text, t.p);
            buf_free(&t);
            if (ct) e->flowed = flowed && !any_page;
        } else if (v && any_text && str_ieq(type, "text/html")) { // the letter, and behind it the footer of a list: its words are text as well (766)
            if (text.n && text.p[text.n - 1] != '\n') buf_ch(&text, '\n');
            html_words(v, strlen(v), &text);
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
// CalEvent.rrule has a rule and, in lines of their own, "RDATE:" with single dates more, in UTC. The rule: the first line that is one; malloc'd, NULL: there is none
static char *rule_line(const char *rrule) {
    for (const char *s = rrule; s && *s; s += strcspn(s, "\n"), s += *s == '\n') if (*s != '\n' && !str_istarts(s, "RDATE:")) return xstrndup(s, strcspn(s, "\n"));
    return NULL;
}
typedef Vec(i64) Dates;
static void extra_dates(const char *rrule, Dates *out) {
    for (const char *s = rrule; s && *s; s += strcspn(s, "\n"), s += *s == '\n')
        for (const char *p = str_istarts(s, "RDATE:") ? s + 6 : NULL; p;) {
            Local t = {0};
            if (sscanf(p, "%4d%2d%2dT%2d%2d%2d", &t.y, &t.mo, &t.d, &t.h, &t.mi, &t.s) >= 3) vec_push(out, days_of(t.y, t.mo, t.d) * 86400 + t.h * 3600 + t.mi * 60 + t.s);
            p += strcspn(p, ",\n");
            p = *p == ',' ? p + 1 : NULL;
        }
}
static int by_time(const void *a, const void *b) { i64 x = *(const i64 *)a, y = *(const i64 *)b; return (x > y) - (x < y); }
static void beside_rule(const CalEvent *e, const char *rrule, Dates *days) { // a day in the list that the rule does not give is one more, changed or not: only those stay
    enum { ROOM = 4096, ROUNDS = 20, MOST = 5000 }; // a list of any length costs so many looks at the rule, and no more
    const CalEvent rule = {.start = e->start, .zone = e->zone, .all_day = e->all_day, .rrule = (char *)rrule};
    i64 *given = days->n ? xmalloc(ROOM * sizeof *given) : NULL;
    if (days->n) qsort(days->v, (size_t)days->n, sizeof *days->v, by_time);
    int more = 0, i = 0;
    for (int round = 0; i < days->n && more < MOST && round < ROUNDS; round++) {
        const int n = rrule_expand(&rule, days->v[i], days->v[days->n - 1] + 1, given, ROOM);
        const i64 seen = n == ROOM ? given[n - 1] : INT64_MAX;
        for (int k = 0; i < days->n && days->v[i] <= seen && more < MOST; i++) {
            while (k < n && given[k] < days->v[i]) k++;
            if ((k == n || given[k] != days->v[i]) && (!more || days->v[more - 1] != days->v[i])) days->v[more++] = days->v[i];
        }
    }
    days->n = more;
    free(given);
}
static void single_dates(const CalEvent *e, Dates *out) { // those that the rule does not give anyway
    char *rule = rule_line(e->rrule);
    extra_dates(e->rrule, out);
    enum { FURTHER = 500 }; // a server keeps one rule. What another one gives stands there day by day, as many as one may ask of it (834)
    bool more = false;
    for (const char *s = e->rrule; s && *s; s += strcspn(s, "\n"), s += *s == '\n') {
        if (*s == '\n' || str_istarts(s, "RDATE:")) continue;
        if (more) {
            char *line = xstrndup(s, strcspn(s, "\n"));
            const CalEvent one = {.start = e->start, .zone = e->zone, .all_day = e->all_day, .rrule = line};
            i64 *day = xmalloc(FURTHER * sizeof *day);
            const int n = rrule_expand(&one, e->start, INT64_C(1) << 40, day, FURTHER);
            for (int i = 0; i < n; i++) vec_push(out, day[i]);
            free(day); free(line);
        }
        more = true;
    }
    beside_rule(e, rule, out);
    free(rule);
}
bool event_extra(const CalEvent *e, i64 t) {
    Dates v = {0};
    bool there = false;
    single_dates(e, &v);
    for (int i = 0; i < v.n; i++) there |= v.v[i] == t;
    vec_free(&v);
    return there;
}
// until: another end than the rule says, 0: none
static void rule_to_json(JW *w, const char *rrule, const char *zone, bool all_day, i64 until) {
    char *rule = rule_line(rrule), *copy = rule, at[24];
    if (!rule) { jw_null(w); return; }
    if (str_istarts(rule, "RRULE:")) copy += 6;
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
    free(rule);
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
static bool on_the_web(const Json *link) { return json_str(link, "href") && !str_istarts(json_str(link, "href"), "data:"); }
static bool a_page(const Json *link) { return on_the_web(link) && !json_str(link, "title") && !json_str(link, "contentType"); } // else it is a file: servers call each of them an enclosure
static const Json *shown_link(const Json *event) { // a page or a call before the files that lie beside it
    const Json *any = NULL;
    for (const Json *l = first(json_get(event, "links")); l; l = l->next) if (a_page(l)) return l; else if (!any && on_the_web(l)) any = l;
    return any;
}
// Stalwart 1 names an organiser by itself for an event with guests whom nobody has asked: under a name made of his address (a UUID of version 5), and he neither comes nor has said anything. As
// long as nothing has been counted they are what they are everywhere else, not invited yet. It counts every change, told or not: so one that we make without a word leaves a word there
// (jmap_unasked_kept), and whoever is asked in the end is asked by somebody who comes himself
static bool nobody_asked(const Json *event, const Json *p) {
    const Json *roles = json_get(p, "roles");
    return json_get(event, "version") && (!json_int(event, "sequence", 0) || str_eq(json_str(p, "scheduleAgent"), "none")) && json_bool(roles, "owner", false) && !json_bool(roles, "attendee", false) && !json_str(p, "participationStatus")
        && p->key && strlen(p->key) == 36 && p->key[8] == '-' && p->key[14] == '5' && p->key[23] == '-';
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
    const Json *loc = first(json_get(j, "locations")), *online = first(json_get(j, "virtualLocations")), *link = shown_link(j);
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
    Local of;
    if (!e->rrule && local_parse(json_str(j, "recurrenceId"), &of)) { // of a series that is not here; it is told where the series takes place
        const char *there = json_str(j, "recurrenceIdTimeZone");
        e->recurrence = to_utc(&of, there ? there : zone, e->all_day);
    }
    Dates more = {0};
    for (const Json *o = members(json_get(j, "recurrenceOverrides")); o; o = o->next) {
        Local t;
        if (!local_parse(o->key, &t)) continue;
        const i64 at = to_utc(&t, zone, e->all_day);
        if (json_bool(o, "excluded", false)) vec_push(&e->exdates, at);
        else if (o->type == J_OBJ) vec_push(&more, at);
    }
    beside_rule(e, e->rrule, &more);
    if (more.n) {
        Buf b = {0};
        buf_fmt(&b, "%s%sRDATE:", e->rrule ? e->rrule : "", e->rrule ? "\n" : "");
        for (int i = 0; i < more.n; i++) {
            char iso[24];
            time_iso(iso, more.v[i]);
            buf_fmt(&b, "%s%.4s%.2s%.2sT%.2s%.2s%.2sZ", i ? "," : "", iso, iso + 5, iso + 8, iso + 11, iso + 14, iso + 17);
        }
        free(e->rrule);
        e->rrule = b.p;
    }
    vec_free(&more);
    const char *organizer = json_str(j, "organizerCalendarAddress");
    if (!organizer) organizer = json_str(json_get(j, "replyTo"), "imip");
    organizer = organizer ? mailto(organizer) : NULL;
    for (const Json *p = members(json_get(j, "participants")); p; p = p->next) {
        const char *email = guest_address(p), *st = json_str(p, "participationStatus");
        const Json *roles = json_get(p, "roles");
        if (nobody_asked(j, p)) continue;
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
    // Who asks is not always among the guests: Stalwart 0.15 leaves him out of a single day of a series, and that day would be nobody's. Not we ourselves: Stalwart 1 names us for an event to which nobody was asked yet
    bool asks = !organizer || !e->guests.n || (mine && mine(organizer, user));
    for (int i = 0; i < e->guests.n; i++) asks |= e->guests.v[i].organizer;
    for (const Json *p = first(json_get(j, "participants")); p && !asks; p = p->next) asks = str_ieq(organizer, guest_address(p)); // he is there, and was left out on purpose
    if (!asks) vec_push(&e->guests, ((Guest){.name = xstrdup(""), .email = line(organizer), .status = 1, .organizer = true}));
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
    Json **tail = &out->child, *v = NULL;
    const Json *old = json_get(o, part);
    if (!last) v = patched(a, old, path + n + 1, value);
    else if (!is_null(value)) v = arena_alloc(a, sizeof *v), *v = *value;
    if (v) v->key = arena_strndup(a, part, k), v->next = NULL;
    for (const Json *c = o && o->type == J_OBJ ? o->child : NULL; c; c = c->next) {
        if (c == old && !v) continue;
        if (c != old) *tail = arena_alloc(a, sizeof **tail), **tail = *c; else *tail = v; // it keeps its place among the others
        (*tail)->next = NULL;
        tail = &(*tail)->next;
        out->len++;
    }
    if (v && !old) *tail = v, out->len++;
    return out;
}
static char *path_of(Arena *a, const char *top, const char *key) { // "a/b", with a slash in b written as the paths want it
    Buf b = {0};
    buf_fmt(&b, "%s/", top);
    for (const char *c = key ? key : ""; *c; c++) { if (*c == '~') buf_str(&b, "~0"); else if (*c == '/') buf_str(&b, "~1"); else buf_ch(&b, *c); }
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
    for (const Json *p = members(patch); p; p = p->next) {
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
    Dates extra = {0};
    bool read = false;
    for (const Json *o = all->child; o; o = o->next) {
        Local t;
        if (o->type != J_OBJ || json_bool(o, "excluded", false) || !local_parse(o->key, &t)) continue;
        if (!o->len) { // {}: like the others. A single date is told in the rule (event_extra); one that the rule gives is there all the same, and has to go with its day
            const i64 at = to_utc(&t, json_str(j, "timeZone"), json_bool(j, "showWithoutTime", false));
            if (!read) { CalEvent e = {0}; read = true; if (jmap_event_from_json(j, &e, NULL, NULL)) extra_dates(e.rrule, &extra); event_clear(&e); }
            if (extra.n && bsearch(&at, extra.v, (size_t)extra.n, sizeof *extra.v, by_time)) continue;
        }
        static const char *const DROP[] = {"recurrenceRule", "recurrenceRules", "recurrenceOverrides", "excludedRecurrenceRules"};
        const Json *base = j;
        for (int i = 0; i < COUNT(DROP); i++) if (json_get(j, DROP[i])) base = patched(a, base, DROP[i], NULL);
        Json at = {.type = J_STR, .str = o->key, .len = (int)strlen(o->key)};
        base = patched(a, base, "start", &at);
        const Json *healed = jmap_day_healed(a, NULL, j, o);
        (*out)[n] = jmap_json_patched(a, base, healed ? healed : o);
        (*ids)[n++] = o->key;
    }
    vec_free(&extra);
    return n;
}
i64 jmap_event_occurrence(const Json *j, const char *id) {
    Local t;
    return local_parse(id, &t) ? to_utc(&t, json_str(j, "timeZone"), json_bool(j, "showWithoutTime", false)) : 0;
}

static const char *guest_status(const Guest *g) { return STATUS[g->organizer && !g->status ? 1 : CLAMP(g->status, 0, 3)]; }
static void guest_to_json(JW *w, const Guest *g) {
    char address[400];
    snprintf(address, sizeof address, "mailto:%.380s", g->email ? g->email : "");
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
    jw_kstr(w, "participationStatus", guest_status(g));
    if (!g->organizer) jw_kbool(w, "expectReply", true);
    jw_end_obj(w);
}
static void guests_to_json(JW *w, const CalEvent *e, bool day) { // day: one of a series, which cannot have an organiser of its own (Stalwart 1.3 refuses it)
    jw_key(w, "participants");
    if (!e->guests.n) { jw_null(w); if (!day) { jw_key(w, "organizerCalendarAddress"); jw_null(w); } return; }
    char to[400] = "";
    jw_obj(w);
    for (int i = 0; i < e->guests.n; i++) {
        const Guest *g = &e->guests.v[i];
        char key[24];
        snprintf(key, sizeof key, "p%d", i + 1);
        if (g->organizer && !*to) snprintf(to, sizeof to, "mailto:%.380s", g->email ? g->email : "");
        jw_key(w, key);
        guest_to_json(w, g);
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
    if (!old || old->all_day != e->all_day || !str_eq(zone_name(old), zone)) jw_kstr(w, "timeZone", day && old->all_day ? NULL : zone);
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
static void excluded(JW *w) { jw_obj(w); jw_kbool(w, "excluded", true); jw_end_obj(w); }
// The deleted days of a series and its single dates, by the names that the server has for them
typedef struct { char at[24]; bool gone; } Day;
typedef Vec(Day) Days;
static int by_day(const void *a, const void *b) { const Day *x = a, *y = b; int c = strcmp(x->at, y->at); return c ? c : y->gone - x->gone; }
static void days_of_series(const CalEvent *e, Days *out) {
    Dates more = {0};
    if (e) single_dates(e, &more);
    for (int i = 0; e && i < e->exdates.n + more.n; i++) {
        Day d = {.gone = i < e->exdates.n};
        write_local(d.at, d.gone ? e->exdates.v[i] : more.v[i - e->exdates.n], zone_name(e), e->all_day);
        vec_push(out, d);
    }
    vec_free(&more);
    if (out->n) qsort(out->v, (size_t)out->n, sizeof *out->v, by_day);
    int n = 0;
    for (int i = 0; i < out->n; i++) if (!n || strcmp(out->v[n - 1].at, out->v[i].at)) out->v[n++] = out->v[i]; // deleted is deleted
    out->n = n;
}
static void days_to_json(JW *w, const CalEvent *e, const CalEvent *old) {
    Days now = {0}, was = {0};
    days_of_series(e, &now);
    days_of_series(old, &was);
    if (!old && now.n) { jw_key(w, "recurrenceOverrides"); jw_obj(w); }
    for (int i = 0, k = 0; i < now.n || k < was.n;) {
        const int c = i == now.n ? 1 : k == was.n ? -1 : strcmp(now.v[i].at, was.v[k].at);
        const Day *d = c > 0 ? &was.v[k] : &now.v[i];
        const bool same = !c && now.v[i].gone == was.v[k].gone;
        i += c <= 0; k += c >= 0;
        if (same) continue;
        char key[64];
        snprintf(key, sizeof key, "%s%s", old ? "recurrenceOverrides/" : "", d->at);
        jw_key(w, key);
        if (c > 0) jw_null(w); else if (d->gone) excluded(w); else { jw_obj(w); jw_end_obj(w); }
    }
    if (!old && now.n) jw_end_obj(w);
    vec_free(&now); vec_free(&was);
}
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
    char *rule = rule_line(e->rrule), *before = old ? rule_line(old->rrule) : NULL;
    if (!same_text(before, rule)) { jw_key(&w, "recurrenceRule"); rule_to_json(&w, rule, zone, e->all_day, 0); }
    free(rule); free(before);
    const bool lone = e->recurrence && !(e->rrule && *e->rrule), was_lone = old && old->recurrence; // one day of a series that is not here
    if (lone && (!old || !was_lone || old->recurrence != e->recurrence || !str_eq(zone_name(old), zone))) {
        write_local(t, e->recurrence, zone, e->all_day);
        jw_kstr(&w, "recurrenceId", t);
        jw_kstr(&w, "recurrenceIdTimeZone", zone);
        if (old && !was_lone) { jw_key(&w, "recurrenceOverrides"); jw_null(&w); jw_end_obj(&w); return w.b.p; } // it cannot have both
    } else if (was_lone && !lone) { jw_key(&w, "recurrenceId"); jw_null(&w); jw_key(&w, "recurrenceIdTimeZone"); jw_null(&w); }
    days_to_json(&w, e, old);
    jw_end_obj(&w);
    return w.b.p;
}
static char *exception_json(const CalEvent *master, i64 occurrence, const CalEvent *x, bool told) {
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
        // By the clock of its series: Stalwart 0.15 forgets the zone of a single day, and reads its time in that of the others. Beside whole days, which have
        // none, by the one here and without its name: with it that server takes the day for the one before or after
        CalEvent day = *x;
        if (!x->all_day) day.zone = (char *)(master->all_day ? local_zone() : zone_name(master));
        jw_obj(&w);
        event_properties(&w, &day, &plain, true);
        const bool same = w.b.p[w.b.n - 1] == '{';
        if (told && day.start == plain.start && day.all_day == plain.all_day) jw_kstr(&w, "start", t); // Stalwart 0.15 writes a letter without a time else
        if (told && same) jw_kstr(&w, "freeBusyStatus", x->busy ? "busy" : "free");
        if (told && guests_same(&day, &plain)) guests_to_json(&w, &day, true);
        jw_end_obj(&w);
    }
    jw_end_obj(&w);
    return w.b.p;
}
char *event_exception_json(const CalEvent *master, i64 occurrence, const CalEvent *x) { return exception_json(master, occurrence, x, false); }
char *event_told_json(const CalEvent *master, i64 occurrence, const CalEvent *x) { return exception_json(master, occurrence, x, true); }
char *event_until_json(const CalEvent *master, i64 occurrence) {
    JW w = {0};
    jw_obj(&w);
    jw_key(&w, "recurrenceRule");
    rule_to_json(&w, master->rrule, zone_name(master), master->all_day, occurrence - (master->all_day ? 86400 : 1));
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
static void old_style_guest(Arena *a, const Json *g, JW *w) {
    const char *at = json_str(g, "calendarAddress");
    Json *plain = patched(a, g, "calendarAddress", NULL), *to = NULL;
    if (at) {
        Json v = {.type = J_STR, .str = at, .len = (int)strlen(at)};
        to = patched(a, plain, "sendTo/imip", &v);
        v.str = mailto(at); v.len = (int)strlen(v.str);
        to = patched(a, to, "email", &v);
    }
    Buf b = {0};
    json_write(to ? to : plain, &b);
    jw_raw(w, b.p);
    buf_free(&b);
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
                jw_key(w, g->key);
                old_style_guest(a, g, w);
            }
            jw_end_obj(w);
        } else if (p->type == J_OBJ && str_starts(p->key, "participants/") && !strchr(p->key + strlen("participants/"), '/')) { // one more guest
            jw_key(w, p->key);
            old_style_guest(a, p, w);
        } else {
            json_write(p, &b);
            jw_key(w, p->key);
            jw_raw(w, b.p);
        }
        buf_free(&b);
    }
    jw_end_obj(w);
}
// The other way: one that comes from a server with the older edition goes to another one. There the list of rules is no word that anybody knows, and the series would be refused, or be a single day
const Json *jmap_event_new_style(Arena *a, const Json *j) {
    const Json *rules = json_get(j, "recurrenceRules"), *to = json_get(j, "replyTo"), *who = json_get(j, "participants");
    if (rules) {
        if (first(rules) && is_null(json_get(j, "recurrenceRule"))) j = patched(a, j, "recurrenceRule", first(rules)); // the only one that either of them keeps
        j = patched(a, j, "recurrenceRules", NULL);
    }
    if (to) {
        if (json_str(to, "imip") && !json_str(j, "organizerCalendarAddress")) j = patched(a, j, "organizerCalendarAddress", json_get(to, "imip"));
        j = patched(a, j, "replyTo", NULL);
    }
    for (const Json *g = who && who->type == J_OBJ ? who->child : NULL; g; g = g->next) {
        const Json *at = json_get(json_get(g, "sendTo"), "imip");
        if (!at || at->type != J_STR) continue;
        Json *new_ = patched(a, g, "sendTo", NULL);
        if (!json_str(g, "calendarAddress")) new_ = patched(a, new_, "calendarAddress", at);
        j = patched(a, j, path_of(a, "participants", g->key), new_);
    }
    for (const Json *d = first(json_get(j, "recurrenceOverrides")); d; d = d->next) { // a day may have guests of its own
        const Json *new_ = d->type == J_OBJ && json_get(d, "participants") ? jmap_event_new_style(a, d) : d;
        if (new_ != d) j = patched(a, j, path_of(a, "recurrenceOverrides", d->key), new_);
    }
    return j;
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
    c->shared = is_shared(j, c->shared);
    c->readonly = r && !json_bool(r, "mayWriteAll", false) && !json_bool(r, "mayWriteOwn", false) && !json_bool(r, "mayAddItems", false);
}
void jmap_book_from_json(const Json *j, AddressBook *b) {
    free(b->name);
    b->name = line(json_str(j, "name"));
    b->is_default = json_bool(j, "isDefault", false);
    const Json *r = json_get(j, "myRights");
    b->readonly = r && !json_bool(r, "mayWrite", true);
    b->may_share = json_bool(r, "mayShare", false);
    b->shared = is_shared(j, b->shared);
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
    free(c->card);
    c->card = NULL; // it said what stood there before
}
static char *field_label(const Json *f) {
    const char *l = json_str(f, "label");
    if (l && *l) return line(l);
    const Json *ctx = json_get(f, "contexts"), *kind = json_get(f, "features");
    if (json_bool(kind, "mobile", false) || json_bool(kind, "cell", false)) return xstrdup("mobile");
    if (json_bool(kind, "fax", false)) return xstrdup(json_bool(ctx, "work", false) ? "workfax" : json_bool(ctx, "private", false) ? "homefax" : "fax");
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
static const char *between(const Json *o, const char *usual) { const char *s = json_str(o, "defaultSeparator"); return s ? s : usual; }
// Where the lines that a contact shows stand in a card. The last one is shown among the links too
enum { L_EMAIL, L_PHONE, L_ADDRESS, L_LINK, L_SERVICE, L_LISTS, SHOWN_LISTS = 4 };
static const struct { const char *top, *type, *prop; size_t at; } LISTS[L_LISTS] = {
    {"emails", "EmailAddress", "address", offsetof(Contact, emails)}, {"phones", "Phone", "number", offsetof(Contact, phones)},
    {"addresses", "Address", "full", offsetof(Contact, addresses)}, {"links", "Link", "uri", offsetof(Contact, links)}, {"onlineServices", "OnlineService", "uri", offsetof(Contact, links)}};
// and what there is one of here. A card may have several: the first that says something is shown
enum { O_COMPANY, O_TITLE, O_NICKNAME, O_NOTES, O_ONES };
static const struct { const char *top, *type, *prop; size_t at; } ONES[O_ONES] = {
    {"organizations", "Organization", "name", offsetof(Contact, company)}, {"titles", "Title", "name", offsetof(Contact, title)},
    {"nicknames", "Nickname", "name", offsetof(Contact, nickname)}, {"notes", "Note", "note", offsetof(Contact, notes)}};
typedef typeof(((Contact *)NULL)->emails) Fields;
static Fields *fields_at(const Contact *c, size_t at) { return (Fields *)((char *)c + at); }
static char **text_at(const Contact *c, size_t at) { return (char **)((char *)c + at); }
static const Json *entries(const Json *card, const char *top) { const Json *map = json_get(card, top); return map && map->type == J_OBJ ? map->child : NULL; } // each has a name in the card; a list of some other make has none, and no path leads there (866)
static char *shown_value(int list, const Json *e) { // of an entry; NULL: there is nothing to show. An empty line would go with the next change of something else, and with it what stands beside it, as the name in a chat without its address (862)
    const char *s = json_str(e, LISTS[list].prop);
    char *v = list != L_ADDRESS ? s ? line(list == L_PHONE && str_istarts(s, "tel:") ? s + 4 : s) : NULL : s && *s ? xstrdup(s) : join_components(json_get(e, "components"), between(e, ", "));
    if (v && !*v) free(v), v = NULL;
    return v;
}
static char *shown_label(int list, const Json *e) { return list == L_SERVICE && json_str(e, "service") ? line(json_str(e, "service")) : field_label(e); }
static const Json *shown_one(const Json *card, int one) {
    for (const Json *e = entries(card, ONES[one].top); e; e = e->next) if (json_str(e, ONES[one].prop) && *json_str(e, ONES[one].prop)) return e;
    return NULL;
}
static int birth_date(const Json *e) { // yyyymmdd or mmdd; 0: no birthday, or no whole one
    const Json *d = json_get(e, "date");
    if (!str_eq(json_str(e, "kind"), "birth")) return 0;
    i64 y = json_int(d, "year", 0), mo = json_int(d, "month", 0), day = json_int(d, "day", 0);
    const char *utc = json_str(d, "utc");
    int v[3];
    if (utc && sscanf(utc, "%4d-%2d-%2d", &v[0], &v[1], &v[2]) == 3) y = v[0], mo = v[1], day = v[2];
    return mo >= 1 && mo <= 12 && day >= 1 && day <= 31 ? (int)(CLAMP(y, 0, 9999) * 10000 + mo * 100 + day) : 0;
}
static const Json *shown_birth(const Json *card) {
    for (const Json *e = entries(card, "anniversaries"); e; e = e->next) if (birth_date(e)) return e;
    return NULL;
}
static char *shown_card_name(const Json *name) {
    const char *full = json_str(name, "full");
    return full && *full ? xstrdup(full) : join_components(json_get(name, "components"), between(name, " "));
}
static const char *data_of(const Json *file) { // what it carries itself: behind the comma
    const char *uri = json_str(file, "uri"), *comma = str_istarts(uri, "data:") ? strchr(uri, ',') : NULL;
    return comma && comma[1] ? comma + 1 : NULL;
}
const Json *jmap_card_photo(const Json *card) {
    for (int logo = 0; logo < 2; logo++)
        for (const Json *f = entries(card, "media"); f; f = f->next)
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
    c->name = str_line(shown_card_name(json_get(j, "name")));
    for (int i = 0; i < O_ONES; i++) (i == O_NOTES ? set : set_line)(text_at(c, ONES[i].at), json_str(shown_one(j, i), ONES[i].prop));
    Vec(i64) prefs = {0};
    for (int i = 0; i < L_LISTS; i++)
        for (const Json *e = entries(j, LISTS[i].top); e; e = e->next) {
            char *v = shown_value(i, e);
            Fields *f = fields_at(c, LISTS[i].at);
            if (!v) continue;
            const i64 pref = i == L_EMAIL ? json_int(e, "pref", 101) : 0; // 1 to 100, the smallest is the one he likes best: it comes first, for that one is written to
            int at = i == L_EMAIL ? 0 : f->n;
            while (i == L_EMAIL && at < f->n && prefs.v[at] <= pref) at++;
            vec_push(f, ((Field){0})), vec_push(&prefs, 0);
            memmove(f->v + at + 1, f->v + at, (size_t)(f->n - 1 - at) * sizeof(Field));
            if (i == L_EMAIL) memmove(prefs.v + at + 1, prefs.v + at, (size_t)(prefs.n - 1 - at) * sizeof *prefs.v), prefs.v[at] = pref;
            f->v[at] = (Field){shown_label(i, e), v};
        }
    vec_free(&prefs);
    if (!c->name || !*c->name) { // somebody has to be called something
        const char *s = c->company ? c->company : c->nickname ? c->nickname : c->emails.n ? c->emails.v[0].value : "";
        free(c->name);
        c->name = xstrdup(s);
    }
    c->birthday = birth_date(shown_birth(j));
    c->is_group = str_eq(json_str(j, "kind"), "group");
    c->favorite = json_bool(json_get(j, "keywords"), "favorite", false);
    const Json *f = jmap_card_photo(j);
    *photo = (ContactPhoto){.data = data_of(f) ? json_str(f, "uri") : NULL, .blob = json_str(f, "blobId")};
    c->photo_there = photo->data || photo->blob;
}
const char *picture_type(const void *p, size_t n) {
    static const struct { const char *begin; u8 len; const char *type; } KNOWN[] = {{"\xFF\xD8\xFF", 3, "image/jpeg"}, {"\x89PNG", 4, "image/png"}, {"GIF8", 4, "image/gif"}};
    for (int i = 0; i < COUNT(KNOWN); i++) if (n > KNOWN[i].len && !memcmp(p, KNOWN[i].begin, KNOWN[i].len)) return KNOWN[i].type;
    return n > 12 && !memcmp(p, "RIFF", 4) && !memcmp((const char *)p + 8, "WEBP", 4) ? "image/webp" : NULL;
}
char *contact_photo_json(char *json, bool made, const Buf *file) {
    const char *type = file ? picture_type(file->p, file->n) : NULL;
    size_t n = strlen(json);
    if (!n || json[n - 1] != '}' || (made && !type)) return json;
    Buf b = {0};
    if (made) buf_ch(&b, '{');
    else { buf_add(&b, json, n - 1); if (n > 2) buf_ch(&b, ','); }
    buf_str(&b, "\"" CARD_PHOTO "\":");
    if (!type) buf_str(&b, "null");
    else {
        buf_fmt(&b, "{\"@type\":\"Media\",\"kind\":\"photo\",\"mediaType\":\"%s\",\"uri\":\"data:%s;base64,", type, type);
        base64_encode(file->p, file->n, false, &b);
        buf_str(&b, "\"}");
    }
    buf_ch(&b, '}');
    if (made) { char *whole = object_patched_json(json, b.p); buf_free(&b); free(json); return whole; }
    free(json);
    return b.p;
}

// ── A new card ──────────────────────────────────────────────────
static void write_field(JW *w, int list, const Field *f) { // one entry
    const char *l = f->label;
    jw_obj(w);
    jw_kstr(w, "@type", LISTS[list].type);
    jw_kstr(w, LISTS[list].prop, f->value ? f->value : "");
    if (str_ieq(l, "work") || str_ieq(l, "home")) {
        jw_key(w, "contexts"); jw_obj(w); jw_kbool(w, str_ieq(l, "work") ? "work" : "private", true); jw_end_obj(w);
    } else if (list == L_PHONE && (str_ieq(l, "mobile") || str_ieq(l, "fax") || str_ieq(l, "workfax") || str_ieq(l, "homefax"))) {
        jw_key(w, "features"); jw_obj(w); jw_kbool(w, str_ieq(l, "mobile") ? "mobile" : "fax", true); jw_end_obj(w);
        if (!str_ieq(l, "mobile") && !str_ieq(l, "fax")) jw_key(w, "contexts"), jw_obj(w), jw_kbool(w, str_istarts(l, "work") ? "work" : "private", true), jw_end_obj(w);
    } else if (l && *l) jw_kstr(w, "label", l);
    jw_end_obj(w);
}
static void write_date(JW *w, int birthday) {
    jw_obj(w);
    jw_kstr(w, "@type", "PartialDate");
    if (birthday >= 10000) jw_kint(w, "year", birthday / 10000);
    jw_kint(w, "month", birthday / 100 % 100); jw_kint(w, "day", birthday % 100);
    jw_end_obj(w);
}
static void write_birth(JW *w, int birthday) {
    jw_obj(w); jw_kstr(w, "@type", "Anniversary"); jw_kstr(w, "kind", "birth"); jw_key(w, "date"); write_date(w, birthday); jw_end_obj(w);
}
static void write_one(JW *w, int one, const char *v) { jw_obj(w); jw_kstr(w, "@type", ONES[one].type); jw_kstr(w, ONES[one].prop, v); jw_end_obj(w); }
char *contact_to_json(const Contact *c, const char *(*member)(int id)) {
    JW w = {0};
    u8 r[16];
    char uid[48], key[12];
    random_bytes(r, sizeof r);
    r[6] = (u8)((r[6] & 15) | 0x40);
    r[8] = (u8)((r[8] & 63) | 0x80);
    snprintf(uid, sizeof uid, "urn:uuid:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7],
             r[8], r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
    jw_obj(&w);
    jw_kstr(&w, "@type", "Card");
    jw_kstr(&w, "version", "1.0");
    jw_kstr(&w, "uid", uid);
    if (c->is_group) jw_kstr(&w, "kind", "group");
    jw_key(&w, "name"); jw_obj(&w); jw_kstr(&w, "full", c->name ? c->name : ""); jw_end_obj(&w);
    for (int i = 0; i < O_ONES; i++) {
        const char *v = *text_at(c, ONES[i].at);
        if (v && *v) jw_key(&w, ONES[i].top), jw_obj(&w), jw_key(&w, "1"), write_one(&w, i, v), jw_end_obj(&w);
    }
    for (int i = 0; i < SHOWN_LISTS; i++) {
        const Fields *f = fields_at(c, LISTS[i].at);
        if (!f->n) continue;
        jw_key(&w, LISTS[i].top); jw_obj(&w);
        for (int k = 0; k < f->n; k++) { snprintf(key, sizeof key, "%d", k + 1); jw_key(&w, key); write_field(&w, i, &f->v[k]); }
        jw_end_obj(&w);
    }
    if (c->birthday) jw_key(&w, "anniversaries"), jw_obj(&w), jw_key(&w, "1"), write_birth(&w, c->birthday), jw_end_obj(&w);
    if (c->favorite) jw_key(&w, "keywords"), jw_obj(&w), jw_kbool(&w, "favorite", true), jw_end_obj(&w);
    if (c->is_group && member) {
        jw_key(&w, "members");
        jw_obj(&w);
        for (int i = 0; i < c->members.n; i++) { const char *id = member(c->members.v[i]); if (id) jw_kbool(&w, id, true); }
        jw_end_obj(&w);
    }
    jw_end_obj(&w);
    return w.b.p;
}

// ── A card, changed where somebody has changed it, and nowhere else ──
// Other programs write into the same card what is not shown here: a wedding day, a second company, which number is preferred, how a
// name is made up. So a patch names each thing by its path, "phones/p1/number", in the words of the card that is there
static void path_word(Buf *b, const char *s) { for (; *s; s++) { if (*s == '~') buf_str(b, "~0"); else if (*s == '/') buf_str(b, "~1"); else buf_ch(b, *s); } }
static void path_key(JW *w, const char *a, const char *b, const char *c) { // c NULL: the whole entry
    Buf p = {0};
    path_word(&p, a);
    if (b) buf_ch(&p, '/'), path_word(&p, b);
    if (c) buf_ch(&p, '/'), path_word(&p, c);
    jw_key(w, p.p ? p.p : ""); // an entry may be called so
    buf_free(&p);
}
static void fresh_key(JW *w, const char *top) { // of its own, as another computer may be adding something just now
    u32 r;
    char key[16];
    random_bytes(&r, sizeof r);
    snprintf(key, sizeof key, "f%07x", r >> 4);
    path_key(w, top, key, NULL);
}
static void put_json(JW *w, const Json *j) { Buf b = {0}; json_write(j, &b); jw_raw(w, b.p); buf_free(&b); }
static void put_flags(JW *w, const char *top, const Json *e, const char *what, const char *on, const char *const *off) { // {"work": true, ...}: one on, some off, and the others stay
    const Json *was = json_get(e, what);
    if (was && was->type != J_OBJ) was = NULL;
    bool differs = on && !json_bool(was, on, false), any = on;
    for (const Json *x = first(was); x; x = x->next) {
        bool goes = false;
        for (int i = 0; off[i]; i++) goes |= str_eq(off[i], x->key);
        differs |= goes, any |= !goes;
    }
    if (!differs) return;
    path_key(w, top, e->key, what);
    if (!any) { jw_null(w); return; }
    jw_obj(w);
    for (const Json *x = first(was); x; x = x->next) {
        bool goes = str_eq(x->key, on);
        for (int i = 0; off[i]; i++) goes |= str_eq(off[i], x->key);
        if (!goes) jw_key(w, x->key), put_json(w, x);
    }
    if (on) jw_kbool(w, on, true);
    jw_end_obj(w);
}
static void put_label(JW *w, int list, const Json *e, const char *label) {
    const char *top = LISTS[list].top;
    const bool phone = list == L_PHONE, work_fax = phone && str_ieq(label, "workfax"), home_fax = phone && str_ieq(label, "homefax"), work = str_ieq(label, "work") || work_fax, home = str_ieq(label, "home") || home_fax,
        mobile = phone && str_ieq(label, "mobile"), fax = phone && (str_ieq(label, "fax") || work_fax || home_fax);
    if (list == L_SERVICE && json_str(e, "service")) { path_key(w, top, e->key, "service"); jw_str(w, label ? label : ""); return; }
    if (label && *label && !work && !home && !mobile && !fax) { path_key(w, top, e->key, "label"); jw_str(w, label); return; }
    if (json_get(e, "label")) path_key(w, top, e->key, "label"), jw_null(w);
    if (phone) put_flags(w, top, e, "features", mobile ? "mobile" : fax ? "fax" : NULL, (const char *const[]){mobile ? "fax" : "mobile", mobile ? "fax" : "cell", mobile || fax ? NULL : "fax", NULL});
    if (!mobile) put_flags(w, top, e, "contexts", work ? "work" : home ? "private" : NULL, (const char *const[]){home ? "work" : "private", work || home ? NULL : "work", NULL});
}
// The parts that a name or an address is made of, after a change of its text. Only the part that was changed changes; false: it cannot be said which one that is
static bool parts_changed(JW *w, const Json *parts, const char *was, const char *now, bool name) {
    #define GAP(c) (strchr(" ,\n", c) != NULL)
    size_t p = 0, s = 0, n = strlen(was), k = strlen(now);
    while (p < n && p < k && was[p] == now[p]) p++;
    while (s < n - p && s < k - p && was[n - s - 1] == now[k - s - 1]) s++;
    while (p && !GAP(was[p - 1]) && ((p < n && !GAP(was[p])) || (p < k && !GAP(now[p])))) p--; // whole words
    while (s && !GAP(was[n - s]) && ((n - s > p && !GAP(was[n - s - 1])) || (k - s > p && !GAP(now[k - s - 1])))) s--;
    size_t e = n - s, f = k - s;
    while (e > p && GAP(was[e - 1])) e--;
    while (f > p && GAP(now[f - 1])) f--;
    #undef GAP
    if (e <= p) return false; // only something new
    const char *at = was;
    const Json *hit = NULL;
    size_t from = 0;
    for (const Json *c = first(parts); c; c = c->next) {
        const char *v = json_str(c, "value"), *there = v && *v ? strstr(at, v) : NULL;
        if (!v || !*v) continue;
        if (!there) return false; // the text says something else than its parts
        at = there + strlen(v);
        if ((size_t)(there - was) <= p && (size_t)(at - was) >= e) hit = c, from = (size_t)(there - was);
    }
    if (!hit || str_eq(json_str(hit, "kind"), "separator")) return false;
    const char *v = json_str(hit, "value");
    const size_t len = strlen(v), a = p - from, b = e - from;
    Buf text = {0};
    buf_add(&text, v, a); buf_add(&text, now + p, f - p); buf_add(&text, v + b, len - b);
    // "Nino Beridze", "Nino B. Beridze": a name more, not another family name
    const size_t more = name && text.n > len + 1 && text.p[text.n - len - 1] == ' ' && !strcmp(text.p + text.n - len, v) ? text.n - len - 1 : 0;
    const Json *cut = NULL; // what stood between it and the others goes with it
    if (!text.n) {
        if (hit->next && str_eq(json_str(hit->next, "kind"), "separator")) cut = hit->next;
        else for (const Json *c = first(parts); c; c = c->next) if (c->next == hit && str_eq(json_str(c, "kind"), "separator")) cut = c;
    }
    jw_arr(w);
    for (const Json *c = first(parts); c; c = c->next) {
        if (c == cut) continue;
        if (c != hit) { put_json(w, c); continue; }
        if (more) {
            jw_obj(w); jw_kstr(w, "kind", str_eq(json_str(hit, "kind"), "surname") ? "given2" : json_str(hit, "kind")); jw_key(w, "value"); jw_strn(w, text.p, (int)more); jw_end_obj(w);
            put_json(w, c);
        } else if (text.n) {
            jw_obj(w);
            for (const Json *x = first(c); x; x = x->next) { if (str_eq(x->key, "phonetic")) continue; jw_key(w, x->key); if (str_eq(x->key, "value")) jw_str(w, text.p); else put_json(w, x); }
            jw_end_obj(w);
        }
    }
    jw_end_arr(w);
    buf_free(&text);
    return true;
}
static bool parts_say(const char *list, const char *sep, const char *now) {
    Arena a = {0};
    char *all = join_components(json_parse(&a, list, strlen(list)), sep);
    const bool yes = str_eq(all, now);
    free(all);
    arena_free(&a);
    return yes;
}
static void put_name(JW *w, const Json *card, const char *now) {
    const Json *name = json_get(card, "name"), *parts = json_get(name, "components");
    char *was = shown_card_name(name);
    const char *full = json_str(name, "full");
    JW list = {0};
    const bool known = was && parts && first(parts) && parts_changed(&list, parts, was, now, true);
    if (!known || full || !parts_say(list.b.p, between(name, " "), now)) path_key(w, "name", "full", NULL), jw_str(w, now);
    if (known) path_key(w, "name", "components", NULL), jw_raw(w, list.b.p);
    else if (parts) { // they would say the old name; and without them there is nothing to be in order
        static const char *const THEIRS[] = {"components", "isOrdered", "defaultSeparator"};
        for (int i = 0; i < COUNT(THEIRS); i++) if (json_get(name, THEIRS[i])) path_key(w, "name", THEIRS[i], NULL), jw_null(w);
    }
    if (json_get(name, "sortAs")) path_key(w, "name", "sortAs", NULL), jw_null(w);
    buf_free(&list.b);
    free(was);
}
static void put_address(JW *w, const Json *e, const char *now) {
    const Json *parts = json_get(e, "components");
    const char *full = json_str(e, "full");
    char *was = shown_value(L_ADDRESS, e);
    JW list = {0};
    const bool known = was && first(parts) && parts_changed(&list, parts, was, now, false);
    if (!known || (full && *full) || !parts_say(list.b.p, between(e, ", "), now)) path_key(w, "addresses", e->key, "full"), jw_str(w, now);
    if (known) path_key(w, "addresses", e->key, "components"), jw_raw(w, list.b.p);
    else if (parts) path_key(w, "addresses", e->key, "components"), jw_null(w);
    if (json_get(e, "coordinates")) path_key(w, "addresses", e->key, "coordinates"), jw_null(w); // another place
    for (const Json *c = first(parts); c && json_get(e, "countryCode"); c = c->next)
        if (str_eq(json_str(c, "kind"), "country") && json_str(c, "value") && !strstr(now, json_str(c, "value"))) path_key(w, "addresses", e->key, "countryCode"), jw_null(w);
    buf_free(&list.b);
    free(was);
}
typedef struct { const Json *e; int list; char *label, *value; bool used; } Shown;
static bool same_label(const char *a, const char *b) {
    static const char *const known[] = {"home", "work", "mobile", "fax", "workfax", "homefax"};
    if (!a) a = "";
    if (!b) b = "";
    for (int i = 0; i < COUNT(known); i++) if (str_ieq(a, known[i])) return str_ieq(b, known[i]);
    return !strcmp(a, b);
}
static bool same_words(const char *a, const char *b) { return !strcmp(a ? a : "", b ? b : ""); }
static void patch_list(JW *w, const Json *card, int kind, const Fields *from, const Fields *to) {
    int *pair = xmalloc((size_t)(to->n + from->n + 1) * sizeof *pair), *back = pair + to->n; // of each new line the old one, and the other way round
    for (int i = 0; i < to->n; i++) pair[i] = -1;
    for (int i = 0; i < from->n; i++) back[i] = -1;
    // Two lines may say the same and still be two: those before and after what was changed are what they were
    #define SAME_LINE(i, k) (same_words(from->v[i].value, to->v[k].value) && same_label(from->v[i].label, to->v[k].label))
    for (int i = 0; i < MIN(from->n, to->n) && SAME_LINE(i, i); i++) pair[i] = back[i] = i;
    for (int i = from->n - 1, k = to->n - 1; i >= 0 && k >= 0 && back[i] < 0 && pair[k] < 0 && SAME_LINE(i, k); i--, k--) pair[k] = i, back[i] = k;
    #undef SAME_LINE
    for (int pass = 0; pass < 3; pass++) // the same; another label; another value under the same label
        for (int i = 0; i < from->n; i++)
            for (int k = 0; k < to->n && back[i] < 0; k++) {
                const Field *a = &from->v[i], *b = &to->v[k];
                if (pair[k] < 0 && (pass == 2 || same_words(a->value, b->value)) && (pass == 1 || same_label(a->label, b->label))) pair[k] = i, back[i] = k;
            }
    Vec(Shown) all = {0};
    for (int l = kind; l < (kind == L_LINK ? L_LISTS : kind + 1); l++)
        for (const Json *e = entries(card, LISTS[l].top); e; e = e->next) {
            char *v = shown_value(l, e);
            if (v) vec_push(&all, ((Shown){e, l, shown_label(l, e), v, false}));
        }
    Shown **here = xcalloc((size_t)from->n + 1, sizeof *here); // the entry of each old line; NULL: it is no longer there
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < from->n; i++)
            for (int k = 0; k < all.n && !here[i]; k++) {
                Shown *s = &all.v[k];
                if (s->used || !same_words(s->value, from->v[i].value) || (!pass && !same_label(s->label, from->v[i].label))) continue;
                if (pass && back[i] < 0) continue; // somebody else has written there: it is not ours to take away
                s->used = true, here[i] = s;
            }
    for (int i = 0; i < from->n; i++) {
        const Shown *s = here[i];
        const Field *f = &from->v[i], *t = back[i] < 0 ? NULL : &to->v[back[i]];
        if (!s) continue;
        const char *top = LISTS[s->list].top;
        if (!t) { path_key(w, top, s->e->key, NULL); jw_null(w); continue; }
        if (!same_label(f->label, t->label)) put_label(w, s->list, s->e, t->label);
        if (same_words(f->value, t->value)) continue;
        if (s->list == L_ADDRESS) put_address(w, s->e, t->value ? t->value : "");
        else path_key(w, top, s->e->key, LISTS[s->list].prop), jw_str(w, t->value ? t->value : "");
    }
    for (int k = 0; k < to->n; k++) {
        const Field *t = &to->v[k];
        bool there = pair[k] >= 0 && (here[pair[k]] || (same_words(from->v[pair[k]].value, t->value) && same_label(from->v[pair[k]].label, t->label)));
        for (int i = 0; i < all.n && !there; i++) if (!all.v[i].used && same_words(all.v[i].value, t->value)) there = all.v[i].used = true; // it has come from elsewhere meanwhile
        if (!there) fresh_key(w, LISTS[kind].top), write_field(w, kind, t);
    }
    for (int i = 0; i < all.n; i++) free(all.v[i].label), free(all.v[i].value);
    vec_free(&all);
    free(here); free(pair);
}
static const char *uid_bare(const char *s) { return str_istarts(s, "urn:uuid:") ? s + 9 : s; }
char *contact_patch_json(const char *text, const Contact *from, const Contact *to, const char *(*member)(int id)) {
    Arena arena = {0};
    const Json *card = json_parse(&arena, text, strlen(text));
    JW w = {0};
    jw_obj(&w);
    if (!same_words(from->name, to->name)) put_name(&w, card, to->name ? to->name : "");
    for (int i = 0; i < O_ONES; i++) {
        const char *v = *text_at(to, ONES[i].at), *top = ONES[i].top;
        const Json *e = shown_one(card, i);
        if (same_words(v, *text_at(from, ONES[i].at))) continue;
        if (!e) { if (v && *v) fresh_key(&w, top), write_one(&w, i, v); continue; }
        const bool whole = (!v || !*v) && !first(json_get(e, "units")); // a department stays, also without its company
        path_key(&w, top, e->key, whole ? NULL : ONES[i].prop);
        if (v && *v) jw_str(&w, v); else jw_null(&w);
    }
    for (int i = 0; i < SHOWN_LISTS; i++) patch_list(&w, card, i, fields_at(from, LISTS[i].at), fields_at(to, LISTS[i].at));
    if (from->birthday != to->birthday) {
        const Json *e = shown_birth(card);
        if (e) path_key(&w, "anniversaries", e->key, to->birthday ? "date" : NULL); else if (to->birthday) fresh_key(&w, "anniversaries");
        if (!to->birthday) { if (e) jw_null(&w); } else if (e) write_date(&w, to->birthday); else write_birth(&w, to->birthday);
    }
    if (from->favorite != to->favorite) { path_key(&w, "keywords", "favorite", NULL); if (to->favorite) jw_bool(&w, true); else jw_null(&w); }
    for (int pass = 0; pass < 2 && member; pass++) { // who goes, who comes
        const Contact *a = pass ? to : from, *b = pass ? from : to;
        for (int i = 0; i < a->members.n; i++) {
            bool both = false;
            for (int k = 0; k < b->members.n && !both; k++) both = a->members.v[i] == b->members.v[k];
            const char *id = both ? NULL : member(a->members.v[i]);
            if (!id) continue;
            for (const Json *x = entries(card, "members"); x; x = x->next) if (str_ieq(uid_bare(x->key), uid_bare(id))) { id = x->key; break; } // as the group calls him, or he would stay in it (962)
            path_key(&w, "members", id, NULL);
            if (pass) jw_bool(&w, true); else jw_null(&w);
        }
    }
    jw_end_obj(&w);
    arena_free(&arena);
    return w.b.p;
}

// Undo and redo: what differs between two states of a card, laid into the one that is there now. What somebody else has written
// since stays as it is
static bool says_nothing(const Json *j) { return is_null(j) || (j->type == J_OBJ && !j->child); }
static bool alike(const Json *a, const Json *b) { // whatever the order, and with or without the names of the types, as servers write them anew
    if (says_nothing(a) || says_nothing(b)) return says_nothing(a) && says_nothing(b);
    if (a->type != b->type) return false;
    if (a->type == J_STR) return !strcmp(a->str, b->str);
    if (a->type == J_NUM) return a->num == b->num;
    if (a->type == J_BOOL) return a->b == b->b;
    if (a->type == J_ARR) {
        const Json *x = a->child, *y = b->child;
        while (x && y && alike(x, y)) x = x->next, y = y->next;
        return !x && !y;
    }
    for (int pass = 0; pass < 2; pass++)
        for (const Json *x = (pass ? b : a)->child; x; x = x->next) if (!str_eq(x->key, "@type") && (!pass || !json_get(a, x->key)) && !alike(x, json_get(pass ? a : b, x->key))) return false;
    return true;
}
static bool same_name(const Json *a, const Json *b) { // as it is read: a server writes the parts and their order anew (1023)
    char *x = shown_card_name(a), *y = shown_card_name(b);
    const bool same = str_eq(x, y);
    free(x); free(y);
    return same;
}
static bool in_text(const char *key) { return str_eq(key, "full") || str_eq(key, "components") || str_eq(key, "coordinates") || str_eq(key, "countryCode"); } // of an address: they go together
static void step_over(JW *w, const char *a, const char *b, const Json *from, const Json *to, const Json *now) {
    static const char *const NOT[] = {"id", "uid", "blobId", "created", "updated", "media", "addressBookIds", "@type", "version"}; // the server's own; and the photo has a way of its own
    bool moved = false; // somebody else has written another address since
    for (const Json *x = b && str_eq(a, "addresses") ? first(from) : NULL; x; x = x->next) moved |= in_text(x->key) && !alike(x, json_get(now, x->key));
    for (int pass = 0; pass < 2; pass++)
        for (const Json *x = first(pass ? to : from); x; x = x->next) {
            const Json *f = pass ? json_get(from, x->key) : x, *t = pass ? x : json_get(to, x->key), *n = json_get(now, x->key);
            bool skip = pass && f;
            for (int i = 0; !a && i < COUNT(NOT); i++) skip |= str_eq(x->key, NOT[i]);
            if (skip || alike(f, t)) continue;
            if (!b && (a || !str_eq(x->key, "name")) && (is_null(f) || f->type == J_OBJ) && (is_null(t) || t->type == J_OBJ) && (!a || (f && t))) { step_over(w, a ? a : x->key, a ? x->key : NULL, f, t, n); continue; }
            if (!(!a && str_eq(x->key, "name") ? same_name(n, f) : alike(n, f)) || (moved && in_text(x->key))) continue;
            path_key(w, a ? a : x->key, !a ? NULL : b ? b : x->key, b ? x->key : NULL);
            if (t) put_json(w, t); else jw_null(w);
        }
}
char *card_step_json(const char *now, const char *from, const char *to) {
    Arena arena = {0};
    JW w = {0};
    jw_obj(&w);
    step_over(&w, NULL, NULL, json_parse(&arena, from, strlen(from)), json_parse(&arena, to, strlen(to)), json_parse(&arena, now, strlen(now)));
    jw_end_obj(&w);
    arena_free(&arena);
    return w.b.p;
}
// Two cards become one: a patch for the first with everything that only the second has. What there is one of here, a company or a
// note, is shown elsewhere already (contacts_merged): of the entry shown only what stands beside it is brought
char *card_joined_json(const char *text, const char *other, bool (*same)(const char *a, const char *b, bool phone)) {
    static const char *const MAPS[] = {"emails", "phones", "addresses", "links", "onlineServices", "organizations", "titles", "nicknames", "notes", "anniversaries", "personalInfo", "directories", "cryptoKeys",
                                       "calendars", "schedulingAddresses", "preferredLanguages", "keywords", "relatedTo", "members"};
    Arena arena = {0};
    const Json *card = json_parse(&arena, text, strlen(text)), *o = json_parse(&arena, other, strlen(other));
    JW w = {0};
    jw_obj(&w);
    for (const Json *x = first(o); x; x = x->next) {
        int map = 0;
        while (map < COUNT(MAPS) && !str_eq(MAPS[map], x->key)) map++;
        if (map == COUNT(MAPS)) { // of these there is one
            static const char *const NOT[] = {"@type", "version", "id", "uid", "kind", "blobId", "addressBookIds", "created", "updated", "prodId", "name", "media", "localizations"};
            bool skip = json_get(card, x->key);
            for (int i = 0; i < COUNT(NOT); i++) skip |= str_eq(x->key, NOT[i]);
            if (!skip) path_key(&w, x->key, NULL, NULL), put_json(&w, x);
            continue;
        }
        const Json *mine = json_get(card, x->key);
        if (x->type != J_OBJ) continue;
        const bool words = map >= COUNT(MAPS) - 3; // the name of an entry says who or what it is
        for (const Json *e = first(x); e; e = e->next) {
            bool there = words && json_get(mine, e->key);
            char *v = map < L_LISTS ? shown_value(map, e) : NULL;
            for (const Json *m = words ? NULL : first(mine); m && !there; m = m->next) {
                char *u = v ? shown_value(map, m) : NULL;
                there = v ? u && same(u, v, map == L_PHONE) : alike(m, e);
                free(u);
            }
            free(v);
            if (map == 9 && birth_date(e) && shown_birth(card)) there = true; // two birthdays: the text says the other one
            for (int i = 0; i < O_ONES; i++) if (str_eq(ONES[i].top, x->key) && shown_one(o, i) == e && shown_one(card, i)) {
                bool beside = false;
                for (const Json *p = first(e); p; p = p->next) beside |= !str_eq(p->key, "@type") && !str_eq(p->key, ONES[i].prop) && !str_eq(p->key, "created");
                there |= !beside;
            }
            if (there) continue;
            const bool number = !words && !e->key[strspn(e->key, "0123456789")]; // see reachable: many lists have a "1"
            if (words || !(number || json_get(mine, e->key))) path_key(&w, x->key, e->key, NULL); else fresh_key(&w, x->key);
            put_json(&w, e);
        }
    }
    jw_end_obj(&w);
    arena_free(&arena);
    return w.b.p;
}
char *card_again_json(const char *card) { // one that was deleted, made once more: the same, under the same uid, so that whoever names it still finds it
    static const char *const THEIRS[] = {"id", "blobId", "updated", "myRights"};
    Arena a = {0};
    const Json *o = json_parse(&a, card, strlen(card));
    JW w = {0};
    jw_obj(&w);
    for (const Json *x = first(o); x; x = x->next) {
        bool drop = false;
        for (int i = 0; i < COUNT(THEIRS); i++) drop |= str_eq(x->key, THEIRS[i]);
        if (!drop) jw_key(&w, x->key), put_json(&w, x);
    }
    jw_end_obj(&w);
    arena_free(&a);
    return w.b.p;
}
// A patch whose paths may lead to what is no longer there, or not yet: each is cut where the way ends, and says all from there
static bool says_something(const Json *e) { // an entry of which only the label is left does not
    static const char *const SAYS[] = {"address", "number", "full", "components", "uri", "name", "units", "note", "kind", "value"};
    bool says = e && e->type == J_BOOL;
    for (int i = 0; i < COUNT(SAYS); i++) says |= json_get(e, SAYS[i]) != NULL;
    return says;
}
static bool path_under(const char *path, const char *top);
static Json *reachable(Arena *arena, const Json *now, const Json *patch) {
    Json *out = arena_alloc(arena, sizeof *out), **tail = &out->child;
    *out = (Json){.type = J_OBJ};
    const Json *whole = jmap_json_patched(arena, now, patch);
    for (const Json *p = first(patch); p; p = p->next) {
        const Json *there = now, *then = whole;
        const char *s = p->key;
        int depth = 0; // where the way ends; 0: it does not
        size_t n;
        for (int d = 1; !depth && s[n = strcspn(s, "/")]; d++, s += n + 1) {
            char *part = arena_strndup(arena, s, n), *q = part;
            for (const char *c = part; *c; c++) *q++ = *c == '~' && c[1] ? *++c == '1' ? '/' : '~' : *c;
            *q = 0;
            there = json_get(there, part), then = json_get(then, part);
            if (!there || there->type != J_OBJ) depth = d;
            // Stalwart 0.15 takes no new entry whose name is a number, "emails/1", as we call them in a contact made here (1024): the whole list then
            const size_t len = d == 1 ? strcspn(s + n + 1, "/") : 0;
            if (!depth && len && strspn(s + n + 1, "0123456789") == len && !is_null(p) && !json_get(there, arena_strndup(arena, s + n + 1, len))) depth = d;
        }
        Json put = depth && then ? *then : *p;
        put.key = depth ? arena_strndup(arena, p->key, (size_t)(s - 1 - p->key)) : p->key;
        put.next = NULL;
        bool says = !depth || (then && (depth != 2 || says_something(then)));
        if (depth == 1 && !str_eq(put.key, "name")) { // of its entries those that say something, or are brought whole
            Json **t = &put.child;
            put.len = 0;
            for (const Json *x = first(then); x; x = x->next) {
                const char *path = path_of(arena, put.key, x->key);
                bool whole_one = false;
                for (const Json *y = first(patch); y && !whole_one; y = y->next) whole_one = str_eq(y->key, path);
                if (whole_one || says_something(x)) *t = arena_alloc(arena, sizeof **t), **t = *x, (*t)->next = NULL, t = &(*t)->next, put.len++;
            }
            *t = NULL;
        }
        if (depth) says &= put.child != NULL;
        for (const Json *x = out->child; x; x = x->next) says &= !str_eq(x->key, put.key) && !(depth != 1 && path_under(put.key, x->key));
        if (!says) continue;
        if (depth == 1) { // it says all that the others say of this list
            for (tail = &out->child; *tail;) if (path_under((*tail)->key, put.key)) *tail = (*tail)->next, out->len--; else tail = &(*tail)->next;
        }
        *tail = arena_alloc(arena, sizeof **tail);
        **tail = put;
        tail = &(*tail)->next;
        out->len++;
    }
    return out;
}

// The patch was made for the card `was`, and `now` it is this. The names of the entries do not last: a telephone writes a card anew, by way of a vCard, and then "k2" is what
// "k3" was. So an entry is looked for by what it says, or one number would be written over another one, or the wrong one deleted (865)
static bool says_same(int map, const Json *a, const Json *b) { // whatever else stands beside it
    if (map >= L_LISTS + O_ONES) return birth_date(a) ? birth_date(a) == birth_date(b) : alike(a, b);
    char *x = map < L_LISTS ? shown_value(map, a) : NULL, *y = map < L_LISTS ? shown_value(map, b) : NULL;
    const bool same = map < L_LISTS ? x && y && !strcmp(x, y) : json_str(a, ONES[map - L_LISTS].prop) && str_eq(json_str(a, ONES[map - L_LISTS].prop), json_str(b, ONES[map - L_LISTS].prop));
    free(x); free(y);
    return same;
}
static bool adds_nothing(const Json *x, const Json *y) { // all that x says y says too, if not more. What a file is called at the server is not what it is
    if (!y || x->type != y->type) return false;
    if (x->type != J_OBJ) return alike(x, y);
    for (const Json *p = x->child; p; p = p->next) if (!str_eq(p->key, "@type") && !str_eq(p->key, "blobId") && !str_eq(p->key, "uri") && !adds_nothing(p, json_get(y, p->key))) return false;
    return !json_str(x, "uri") || json_str(x, "kind") || str_eq(json_str(x, "uri"), json_str(y, "uri")); // of a picture ("kind") the address may be another one each time, of a link it is all there is
}
bool jmap_card_news(const Json *was, const Json *now) { // somebody else has written something into it: also a word beside a number, or what is not shown here
    static const char *const NONE[] = {"@type", "version", "uid", "id", "created", "updated", "prodId", "kind", "members", "addressBookIds", "name"}; // of these no news is made
    char *a = shown_card_name(json_get(was, "name")), *b = shown_card_name(json_get(now, "name"));
    bool news = b && *b && !str_eq(a, b);
    free(a); free(b);
    const Json *old = json_get(was, "name"), *new = json_get(now, "name"); // the same name may be written in one piece now, or in parts
    for (const Json *p = new && new->type == J_OBJ ? new->child : NULL; p && !news; p = p->next) {
        const bool made = str_eq(p->key, "full") || str_eq(p->key, "components") || str_eq(p->key, "isOrdered") || str_eq(p->key, "defaultSeparator") || str_eq(p->key, "@type");
        news = made ? str_eq(p->key, "components") && json_get(old, p->key) && !alike(p, json_get(old, p->key)) : !adds_nothing(p, json_get(old, p->key));
    }
    for (const Json *top = now ? now->child : NULL; top && !news; top = top->next) {
        bool none = false;
        for (int i = 0; i < COUNT(NONE); i++) none |= str_eq(top->key, NONE[i]);
        if (none) continue;
        const Json *then = json_get(was, top->key);
        int map = 0;
        while (map < L_LISTS + O_ONES && !str_eq(top->key, map < L_LISTS ? LISTS[map].top : ONES[map - L_LISTS].top)) map++;
        const bool days = str_eq(top->key, "anniversaries"), known = map < L_LISTS + O_ONES || days;
        if (top->type != J_OBJ) { news = !then || !alike(top, then); continue; }
        for (const Json *x = top->child; x && !news; x = x->next) { // the names of the entries do not last, so each is looked for by what it says
            news = true;
            for (const Json *y = then && then->type == J_OBJ ? then->child : NULL; y && news; y = y->next) news = !(x->type == J_OBJ ? alike(x, y) || ((!known || says_same(map, x, y)) && adds_nothing(x, y)) : str_eq(x->key, y->key) && alike(x, y));
        }
    }
    return news;
}
static Json *put_last(Arena *a, Json *o, const Json *x, const char *key) { // a copy of x
    Json **at = &o->child, *put = arena_alloc(a, sizeof *put);
    while (*at) at = &(*at)->next;
    *put = *x;
    put->key = key;
    put->next = NULL;
    o->len++;
    return *at = put;
}
static const Json *entry_moved(int map, const Json *was, const Json *now, const char *top, const Json *b, int *gone) { // where b is now; NULL: under its name, or nowhere. *gone 1: what bears its name now says something else, 2: and is another one
    const Json *there = json_get(json_get(now, top), b->key);
    *gone = 0;
    if (there && alike(b, there)) return NULL;
    for (int pass = 0; pass < 2; pass++) { // the same to the letter; the same words
        if (pass && there && says_same(map, b, there)) return NULL;
        for (const Json *x = entries(now, top); x; x = x->next) {
            const Json *old = json_get(json_get(was, top), x->key); // one that stood there before and still does is another one
            if (pass ? says_same(map, b, x) && !(old && says_same(map, old, x)) : alike(b, x) && !(old && alike(old, x))) return x;
        }
    }
    *gone = there && map < L_LISTS; // of a company or a note there is one, and the last word holds
    for (const Json *x = there ? entries(was, top) : NULL; x; x = x->next) if (x != b && says_same(map, x, there)) *gone = 2;
    return NULL;
}
Json *jmap_card_fitted(Arena *arena, const Json *was, const Json *now, const Json *patch) {
    Json *out = arena_alloc(arena, sizeof *out);
    *out = (Json){.type = J_OBJ};
    for (const Json *p = first(patch); p; p = p->next) {
        const size_t n = strcspn(p->key, "/"), end = p->key[n] ? n + 1 + strcspn(p->key + n + 1, "/") : n;
        const char *top = arena_strndup(arena, p->key, n);
        const Json *b = NULL;
        int map = 0;
        while (map < L_LISTS + O_ONES && !str_eq(map < L_LISTS ? LISTS[map].top : ONES[map - L_LISTS].top, top)) map++;
        for (const Json *x = end > n && (map < L_LISTS + O_ONES || str_eq(top, "anniversaries")) ? entries(was, top) : NULL; x && !b; x = x->next) {
            const char *path = path_of(arena, top, x->key);
            if (strlen(path) == end && !strncmp(path, p->key, end)) b = x;
        }
        int gone = 0;
        const Json *to = b ? entry_moved(map, was, now, top, b, &gone) : NULL;
        if (to) { put_last(arena, out, p, arena_printf(arena, "%s%s", path_of(arena, top, to->key), p->key + end)); continue; }
        // The first note, or another one, and somewhere else somebody has written one meanwhile under a name of its own: both in one, since only one is shown here (1026)
        const Json *mine_ = !str_eq(top, "notes") || end == n ? NULL : !b && !p->key[end] && !shown_one(was, O_NOTES) ? json_get(p, "note") : b && b == shown_one(was, O_NOTES) && str_eq(p->key + end, "/note") && !json_get(json_get(now, top), b->key) ? p : NULL,
            *beside = mine_ && mine_->type == J_STR ? shown_one(now, O_NOTES) : NULL;
        if (beside) {
            const char *mine = mine_->str, *theirs = json_str(beside, "note");
            Json both = {.type = J_STR, .str = strstr(theirs, mine) ? (char *)theirs : strstr(mine, theirs) ? (char *)mine : arena_printf(arena, "%s\n%s", mine, theirs)};
            both.len = (int)strlen(both.str);
            put_last(arena, out, &both, arena_printf(arena, "%s/note", path_of(arena, top, beside->key)));
            continue;
        }
        // Of these there is one here, and somebody else has written there since what nobody here has seen. A company or a job: the last word holds. But what was not seen is not taken away,
        // a note goes under ours, and a wedding day does not become a birthday (967)
        const Json *there = b && map >= L_LISTS ? json_get(json_get(now, top), b->key) : NULL;
        const bool birth = map == L_LISTS + O_ONES && birth_date(b);
        if (birth && json_get(p, "month") && !birth_date(there)) {
            char key[80];
            snprintf(key, sizeof key, "%.60s", b->key);
            for (int i = 2; json_get(json_get(now, top), key); i++) snprintf(key, sizeof key, "f%.60s-%d", b->key, i);
            Json its = {.type = J_OBJ}, kind = {.type = J_STR, .str = "birth", .len = 5}, type = {.type = J_STR, .str = "Anniversary", .len = 11};
            put_last(arena, &its, &type, "@type"); put_last(arena, &its, &kind, "kind"); put_last(arena, &its, p, "date");
            put_last(arena, out, &its, path_of(arena, top, key));
            continue;
        }
        if (there && !alike(b, there) && !says_same(map, b, there)) {
            if (is_null(p)) continue;
            const char *mine = p->type == J_STR && map == L_LISTS + O_NOTES && str_eq(p->key + end, "/note") ? p->str : NULL, *theirs = json_str(there, "note");
            if (mine && !gone && theirs && !strstr(mine, theirs)) {
                Json both = {.type = J_STR, .str = strstr(theirs, mine) ? (char *)theirs : arena_printf(arena, "%s\n%s", mine, theirs)};
                both.len = (int)strlen(both.str);
                put_last(arena, out, &both, p->key);
                continue;
            }
        }
        // As with one that is gone and has left its name free: with a new number it comes back, with a new label alone it does not. A number that nobody here has seen is neither
        // written over nor deleted: rather one line too many
        Json its = {.type = J_OBJ};
        for (const Json *x = gone ? first(patch) : NULL; x; x = x->next) if (!strncmp(x->key, p->key, end) && x->key[end] == '/') put_last(arena, &its, x, x->key);
        const bool says = says_something(first(json_get(jmap_json_patched(arena, NULL, &its), top)));
        if (!gone || (gone == 1 && !says && p->key[end])) { put_last(arena, out, p, p->key); continue; }
        const bool whole = !p->key[end] && !is_null(p);
        if (!says && !whole) continue;
        char key[80];
        int i = 2;
        do snprintf(key, sizeof key, "f%.60s-%d", b->key, i++); while (json_get(json_get(now, top), key));
        const char *path = path_of(arena, top, key);
        if (whole) put_last(arena, out, p, path);
        else if (!json_get(out, path)) put_last(arena, out, json_get(json_get(jmap_json_patched(arena, was, &its), top), b->key), path);
    }
    return reachable(arena, now, out);
}

// ── An order for an event, and what the server has by now ───────
// It was made for the event as we knew it, and may have waited for days. Where its paths lead has to be looked at again: other programs write the list of guests anew, with
// other names in it, and a path into what is not there makes the server refuse all of it, a new time as well (948)
static const char *entry_says(const Json *e) { // by which a guest, a link or a call is known, whatever name it has got
    const char *s = guest_address(e);
    if (!s) s = json_str(e, "uri");
    if (!s) s = json_str(e, "href");
    return s ? s : json_str(e, "blobId");
}
static const char *name_in(Arena *a, const char *s, size_t n) { // of one step of a path
    char *name = arena_strndup(a, s, n), *q = name;
    for (const char *c = name; *c; c++) *q++ = *c == '~' && c[1] ? *++c == '1' ? '/' : '~' : *c;
    *q = 0;
    return name;
}
static const Json *day_joined(Arena *a, const Json *was, const Json *now, const Json *day) { // both have changed this day since: only our difference goes into theirs
    Json *out = arena_alloc(a, sizeof *out);
    *out = (Json){.type = J_OBJ};
    for (const Json *x = now->child; x; x = x->next) {
        const Json *ours = json_get(day, x->key);
        bool under = false; // "participants/p2/name", and we say all of the participants: where we have changed them, for a server may write the same in this other form
        for (const Json *p = day->child; p; p = p->next) under |= path_under(x->key, p->key) && !alike(p, json_get(was, p->key));
        if (ours ? alike(ours, json_get(was, x->key)) : !json_get(was, x->key) && !under) put_last(a, out, x, x->key); else if (ours) put_last(a, out, ours, x->key);
    }
    for (const Json *p = day->child; p; p = p->next) if (!json_get(now, p->key) && !alike(p, json_get(was, p->key))) put_last(a, out, p, p->key);
    return out;
}
const Json *jmap_event_sound(Arena *arena, const Json *event) { // what has to have names, and has none, is not there
    static const char *const NAMED[] = {"participants", "recurrenceOverrides", "locations", "virtualLocations", "links", "alerts", "calendarIds"};
    const Json *is = event;
    for (int i = 0; i < COUNT(NAMED); i++) { const Json *x = json_get(event, NAMED[i]); if (x && x->type != J_OBJ && x->type != J_NULL) is = patched(arena, is, NAMED[i], NULL); }
    return is;
}
char *event_day_there_json(const char *raw, const char *rid) {
    Arena a = {0};
    Buf b = {0};
    const Json *day = raw ? json_get(json_get(json_parse(&a, raw, strlen(raw)), "recurrenceOverrides"), rid) : NULL;
    if (day && day->type == J_OBJ && !json_bool(day, "excluded", false)) json_write(day, &b);
    arena_free(&a);
    return b.p;
}
char *event_day_again_json(char *json, const char *there) {
    static const char *const SAME[] = {"links", "locations", "virtualLocations", "sequence", "updated"}; // more lies in these than is shown, or they are counted by the server
    Arena a = {0};
    const Json *order = json_parse(&a, json, strlen(json)), *day = members(order), *had = json_parse(&a, there, strlen(there));
    if (day && day->type == J_OBJ && had && had->type == J_OBJ) {
        Json ours = {.type = J_OBJ}, theirs = {.type = J_OBJ}, none = {.type = J_OBJ};
        for (const Json *p = day->child; p; p = p->next) {
            bool same = false;
            for (int i = 0; i < 3; i++) for (const Json *h = had->child; h && str_eq(p->key, SAME[i]); h = h->next) same |= str_eq(h->key, p->key) || path_under(h->key, p->key);
            if (!same) put_last(&a, &ours, p, p->key);
        }
        for (const Json *h = had->child; h; h = h->next) if (!str_eq(h->key, SAME[3]) && !str_eq(h->key, SAME[4])) put_last(&a, &theirs, h, h->key);
        JW w = {0};
        jw_obj(&w); jw_key(&w, day->key); put_json(&w, day_joined(&a, &none, &theirs, &ours)); jw_end_obj(&w);
        free(json);
        json = w.b.p;
    }
    arena_free(&a);
    return json;
}
static const Json *guest_in(const Json *who, const char *address) {
    for (const Json *p = members(who); p; p = p->next) if (address && str_ieq(guest_address(p), address)) return p;
    return NULL;
}
static const Json *day_in(Arena *arena, const Json *patch, const char *id) { // the whole of it, as an order names it
    const Json *day = json_get(patch, path_of(arena, "recurrenceOverrides", id));
    return day ? day : json_get(json_get(patch, "recurrenceOverrides"), id);
}
// The days are named by when they would have been. Where one computer moves all of them and another has changed a single day, that day goes along, under its new name: else it stood there twice
static const char *along(Arena *arena, const Json *from, const Json *to, const char *id) { // id, by as much as `to` is later than `from`. NULL: it stays
    const i64 a = from && from->type == J_STR ? time_parse_iso(from->str) : 0, b = to && to->type == J_STR ? time_parse_iso(to->str) : 0, t = time_parse_iso(id);
    if (a <= 0 || b <= 0 || t <= 0 || a == b) return NULL;
    const time_t at = (time_t)(t + b - a);
    struct tm d;
    char text[40];
    gmtime_r(&at, &d); // what the clock shows there: no zone comes into it
    strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%S", &d);
    return arena_strndup(arena, text, strlen(text));
}
static const Json *day_along(Arena *arena, const Json *day, const char *was, const char *is) {
    const Json at = {.type = J_STR, .str = is, .len = (int)strlen(is)};
    return day->type == J_OBJ && str_eq(json_str(day, "start"), was) ? patched(arena, day, "start", &at) : day;
}
static const Json *days_renamed(Arena *arena, const Json *was, const Json *now, const Json *patch) { // they have moved there meanwhile, and the order names a day as it was
    Json *out = NULL;
    for (const Json *p = members(patch); p; p = p->next) {
        const char *day = path_under(p->key, "recurrenceOverrides") ? p->key + sizeof "recurrenceOverrides" : NULL, *id = day ? arena_strndup(arena, day, strcspn(day, "/")) : NULL;
        const char *to = id && !json_get(json_get(now, "recurrenceOverrides"), id) && !json_get(patch, "start") ? along(arena, json_get(was, "start"), json_get(now, "start"), id) : NULL;
        if (to && !out) {
            out = arena_alloc(arena, sizeof *out), *out = (Json){.type = J_OBJ};
            for (const Json *q = members(patch); q != p; q = q->next) put_last(arena, out, q, q->key);
        }
        // and "until then" means as many of them as before (seed 53013)
        const char *until = str_eq(p->key, "recurrenceRule") && json_str(p, "until") && !json_get(patch, "start") ? along(arena, json_get(was, "start"), json_get(now, "start"), json_str(p, "until")) : NULL;
        if (until && !out) {
            out = arena_alloc(arena, sizeof *out), *out = (Json){.type = J_OBJ};
            for (const Json *q = members(patch); q != p; q = q->next) put_last(arena, out, q, q->key);
        }
        if (until) { put_last(arena, out, patched(arena, p, "until", &(Json){.type = J_STR, .str = until, .len = (int)strlen(until)}), p->key); continue; }
        if (out) put_last(arena, out, to ? day_along(arena, p, id, to) : p, to ? arena_printf(arena, "%s%s", path_of(arena, "recurrenceOverrides", to), day + strlen(id)) : p->key);
    }
    return out ? out : patch;
}
static void days_moved_along(Arena *arena, const Json *was, const Json *now, Json *paths) { // the order moves all of them, and does not know of a day that was changed there
    const Json *rule = json_get(now, "recurrenceRule"); // one that was cut short there ends as many days later, too
    const char *until = json_str(rule, "until") && !json_get(paths, "recurrenceRule") && !alike(rule, json_get(was, "recurrenceRule")) ? along(arena, json_get(now, "start"), json_get(paths, "start"), json_str(rule, "until")) : NULL;
    if (until) put_last(arena, paths, patched(arena, rule, "until", &(Json){.type = J_STR, .str = until, .len = (int)strlen(until)}), "recurrenceRule");
    for (const Json *d = members(json_get(now, "recurrenceOverrides")); d; d = d->next) {
        const char *to = json_get(json_get(was, "recurrenceOverrides"), d->key) || json_get(paths, "recurrenceOverrides") || day_in(arena, paths, d->key) ? NULL : along(arena, json_get(now, "start"), json_get(paths, "start"), d->key);
        if (!to || day_in(arena, paths, to)) continue;
        put_last(arena, paths, &(Json){.type = J_NULL}, path_of(arena, "recurrenceOverrides", d->key));
        put_last(arena, paths, day_along(arena, patched(arena, d, "sequence", NULL), d->key, to), path_of(arena, "recurrenceOverrides", to));
    }
}
// One computer takes a guest off all of them while another gives a day a list of its own, with him in it: he is off that day too
static void guests_gone(Arena *arena, const Json *was, const Json *now, const Json *patch, Json *paths) {
    const Json *whole = jmap_json_patched(arena, now, paths);
    for (const Json *g = members(json_get(was, "participants")); g; g = g->next) {
        const char *who = guest_address(g);
        const bool theirs = !guest_in(json_get(now, "participants"), who);
        if (!who || guest_in(json_get(whole, "participants"), who)) continue;
        for (const Json *d = members(json_get(jmap_json_patched(arena, now, paths), "recurrenceOverrides")); d; d = d->next) {
            const Json *him = guest_in(json_get(d, "participants"), who), *there = json_get(json_get(now, "recurrenceOverrides"), d->key), *said = day_in(arena, patch, d->key);
            if (!him || guest_in(json_get(json_get(json_get(was, "recurrenceOverrides"), d->key), "participants"), who)) continue;
            if (theirs ? guest_in(json_get(there, "participants"), who) || !said : said != NULL) continue; // who took him off has left him there
            const char *path = path_of(arena, "recurrenceOverrides", d->key);
            Json *day = patched(arena, d, path_of(arena, "participants", him->key), NULL), *has = NULL;
            for (Json *p = paths->child; p; p = p->next) if (str_eq(p->key, path)) has = p;
            if (has) *has = (Json){.type = J_OBJ, .key = has->key, .next = has->next, .child = day->child, .len = day->len};
            else if (!json_get(paths, "recurrenceOverrides")) put_last(arena, paths, day, path);
            else for (Json *p = paths->child; p; p = p->next) if (str_eq(p->key, "recurrenceOverrides")) { const Json *all = patched(arena, p, d->key, day); p->child = all->child, p->len = all->len; }
        }
    }
}
Json *jmap_event_fitted(Arena *arena, const Json *was, const Json *now, const Json *patch) {
    Json *paths = arena_alloc(arena, sizeof *paths), *out = arena_alloc(arena, sizeof *out);
    *paths = *out = (Json){.type = J_OBJ};
    patch = days_renamed(arena, was, now, patch);
    for (const Json *p = members(patch); p; p = p->next) {
        const size_t n = strcspn(p->key, "/"), end = p->key[n] ? n + 1 + strcspn(p->key + n + 1, "/") : n;
        if (end == n) { put_last(arena, paths, p, p->key); continue; }
        const char *top = arena_strndup(arena, p->key, n), *name = name_in(arena, p->key + n + 1, end - n - 1), *rest = p->key + end;
        const Json *b = json_get(json_get(was, top), name), *there = json_get(json_get(now, top), name);
        if (str_eq(top, "recurrenceOverrides")) {
            const bool both = !*rest && b && there && p->type == J_OBJ && b->type == J_OBJ && there->type == J_OBJ && !json_bool(p, "excluded", false) && !json_bool(b, "excluded", false) && !json_bool(there, "excluded", false) && !alike(b, there);
            put_last(arena, paths, both ? day_joined(arena, b, there, p) : p, p->key);
            continue;
        }
        const char *says = b ? entry_says(b) : NULL;
        if (says && !str_ieq(says, there ? entry_says(there) : NULL)) {
            there = NULL;
            for (const Json *x = members(json_get(now, top)); x && !there; x = x->next) if (str_ieq(entry_says(x), says)) there = x;
        }
        if (there) { put_last(arena, paths, p, arena_printf(arena, "%s%s", path_of(arena, top, there->key), rest)); continue; }
        const bool guest = str_eq(top, "participants");
        if (is_null(p) || (guest && (*rest || b))) continue; // he has been taken out, and the link as well: that is done
        const char *say = json_str(p, "uri") ? json_str(p, "uri") : json_str(p, "href"), *who = guest && !*rest ? guest_address(p) : NULL;
        bool twice = false; // somebody else has invited him too
        for (const Json *x = members(json_get(now, top)); x && !twice; x = x->next) twice = (who && str_ieq(guest_address(x), who)) || (say && str_eq(entry_says(x), say));
        if (twice) continue;
        if (*rest) { // the link that was to be changed is gone, and what it was to be is there all the same
            const Json *whole = json_get(json_get(jmap_json_patched(arena, was, patch), top), name);
            if (whole && !json_get(paths, arena_strndup(arena, p->key, end))) put_last(arena, paths, whole, arena_strndup(arena, p->key, end));
        } else put_last(arena, paths, p, p->key);
    }
    days_moved_along(arena, was, now, paths);
    guests_gone(arena, was, now, patch, paths);
    // And where nothing of the kind is there: "recurrenceOverrides/x" of an event without any has to become the whole of recurrenceOverrides, "recurrenceOverrides/x/title" all of that day
    const Json *whole = jmap_json_patched(arena, now, paths);
    for (const Json *p = members(paths); p; p = p->next) {
        const size_t n = strcspn(p->key, "/"), end = p->key[n] ? n + 1 + strcspn(p->key + n + 1, "/") : n;
        const char *top = arena_strndup(arena, p->key, n), *cut = arena_strndup(arena, p->key, end);
        const Json *there = json_get(now, top), *then = json_get(whole, top);
        if (end == n) put_last(arena, out, p, p->key);
        else if (!there || there->type != J_OBJ) { if (then && !json_get(out, top)) put_last(arena, out, then, top); }
        else if (!p->key[end] || json_get(there, name_in(arena, p->key + n + 1, end - n - 1))) put_last(arena, out, p, p->key);
        else if ((then = json_get(then, name_in(arena, p->key + n + 1, end - n - 1))) && !json_get(out, cut)) put_last(arena, out, then, cut);
    }
    return out;
}
const Json *jmap_day_asked(Arena *arena, const Json *now, const Json *order, const Json *fits) { // he was taken off that day a moment ago, and here he stood on it all the time: so he looks like nothing new
    for (const Json *p = members(order); p; p = p->next) {
        const Json *day = path_under(p->key, "recurrenceOverrides") && !strchr(p->key + sizeof "recurrenceOverrides", '/') ? json_get(fits, p->key) : NULL;
        if (!day || day->type != J_OBJ || json_bool(day, "excluded", false)) continue;
        if (!json_get(day, "participants")) { // it says nothing of its guests: then they are those of the series, and he
            Json *out = arena_alloc(arena, sizeof *out), *is = arena_alloc(arena, sizeof *is), none = {.type = J_OBJ};
            *out = *is = (Json){.type = J_OBJ};
            for (const Json *x = members(day); x; x = x->next) put_last(arena, is, x, x->key);
            put_last(arena, is, json_get(now, "participants") ? json_get(now, "participants") : &none, "participants");
            for (const Json *q = members(fits); q; q = q->next) put_last(arena, out, str_eq(q->key, p->key) ? is : q, q->key);
            fits = out;
        }
        for (const Json *g = members(json_get(p, "participants")); g; g = g->next) {
            const char *who = guest_address(g);
            const Json *there = json_get(json_get(fits, p->key), "participants");
            if (!who || guest_in(json_get(now, "participants"), who) || guest_in(there, who)) continue;
            const char *key = json_get(there, g->key) ? arena_printf(arena, "f%08x", (u32)hash_str(who)) : g->key;
            Json *out = arena_alloc(arena, sizeof *out);
            *out = (Json){.type = J_OBJ};
            for (const Json *q = members(fits); q; q = q->next) put_last(arena, out, str_eq(q->key, p->key) ? patched(arena, q, path_of(arena, "participants", key), g) : q, q->key);
            fits = out;
        }
    }
    return fits;
}
// A day that stood for itself and is like all others by now, as when a guest says yes to it and later to all: with the next change of the series Stalwart forgets that it did, and tells
// everybody that this day is cancelled. One that has a word of its own stays (1084)
Json *jmap_days_stay(Arena *arena, const Json *now, const Json *patch) {
    Json **days, *out = arena_alloc(arena, sizeof *out);
    const char **ids;
    const Json *whole = jmap_json_patched(arena, now, patch);
    *out = (Json){.type = J_OBJ};
    const int n = json_get(patch, "recurrenceOverrides") ? 0 : jmap_event_exceptions(arena, whole, &days, &ids);
    const char *busy = json_str(whole, "freeBusyStatus") ? json_str(whole, "freeBusyStatus") : "busy";
    const Json word = {.type = J_STR, .str = busy, .len = (int)strlen(busy)};
    for (const Json *p = members(patch); p; p = p->next) put_last(arena, out, p, p->key);
    for (int i = 0; i < n; i++) {
        const Json *day = json_get(json_get(whole, "recurrenceOverrides"), ids[i]), at = {.type = J_STR, .str = ids[i], .len = (int)strlen(ids[i])};
        bool same = !json_get(day, "freeBusyStatus");
        for (const Json *x = same ? days[i]->child : NULL; x && same; x = x->next) same = alike(x, str_eq(x->key, "start") ? &at : json_get(whole, x->key));
        if (!same) continue;
        const char *path = path_of(arena, "recurrenceOverrides", ids[i]);
        Json *ours = NULL;
        for (Json *p = out->child; p; p = p->next) if (str_eq(p->key, path)) ours = p;
        if (ours) { // 0.15 needs all of it there, its guests too: it has nothing from the series
            const Json *next = ours->next, *full = json_get(now, "version") ? NULL : patched(arena, ours, "freeBusyStatus", &word);
            *ours = (Json){.type = J_OBJ, .key = path, .next = (Json *)next};
            if (full) ours->child = full->child, ours->len = full->len; else put_last(arena, ours, &word, "freeBusyStatus");
        }
        else if (json_get(json_get(now, "recurrenceOverrides"), ids[i])) put_last(arena, out, &word, arena_printf(arena, "%s/freeBusyStatus", path));
    }
    return out;
}
// Stalwart 0.15 writes about a changed day what stands under that day and nothing more: without the title and the length its guests keep the old one (1105). So all of it is said there. What is
// the same as in the series goes on following it: that server does not see to it
static const char *const DAY_SAYS[] = {"title", "duration", "locations", "description", "organizerCalendarAddress"}; // the last: without it the letter names nobody who asks, and a guest's own Stalwart leaves it alone
static const Json *day_whole(Arena *arena, const Json *day, const Json *series) {
    if (is_null(members(day)) || json_bool(day, "excluded", false)) return day; // a single date beside the rule is like all others
    Json *out = arena_alloc(arena, sizeof *out);
    *out = (Json){.type = J_OBJ};
    for (const Json *p = day->child; p; p = p->next) if (!str_eq(p->key, "updated")) put_last(arena, out, p, p->key); // that is a word of the server's (jmap_day_healed)
    for (int i = 0; i < COUNT(DAY_SAYS); i++) {
        const Json *all = json_get(series, DAY_SAYS[i]);
        bool has = is_null(all);
        for (const Json *p = day->child; p; p = p->next) has |= str_eq(p->key, DAY_SAYS[i]) || path_under(p->key, DAY_SAYS[i]);
        if (!has) put_last(arena, out, all, DAY_SAYS[i]);
    }
    return out;
}
static int days_number(const Json *event) { // the highest that any letter about it can have had
    i64 top = json_int(event, "sequence", 0);
    for (const Json *d = members(json_get(event, "recurrenceOverrides")); d; d = d->next) top = MAX(top, json_int(d, "sequence", 0));
    return (int)CLAMP(top, 0, 1000000000);
}
static void put_number(Arena *arena, Json *o, int number) {
    put_last(arena, o, &(Json){.type = J_NUM, .num = number}, "sequence");
}
static const char OVER[] = "recurrenceOverrides";
static const Json *day_set(const Json *p) { return path_under(p->key, OVER) && !strchr(p->key + sizeof OVER, '/') && !is_null(members(p)) && !json_bool(p, "excluded", false) ? p : NULL; } // the whole of one changed day
static bool pure_days(const Json *now, const Json *patch) { // does the patch write some changed days and nothing else: neither the series nor which days there are
    bool any = false;
    for (const Json *p = members(patch); p; p = p->next) {
        const bool all = str_eq(p->key, OVER) && p->type == J_OBJ;
        if (!all && !day_set(p) && !str_starts(p->key, "calendarIds")) return false;
        for (const Json *d = all ? p->child : day_set(p); d; d = all ? d->next : NULL) {
            const char *name = all ? d->key : d->key + sizeof OVER;
            if (json_bool(d, "excluded", false) || json_bool(json_get(json_get(now, OVER), name), "excluded", false)) return false;
            any = true;
        }
    }
    return any;
}
static bool nobody_yet(Arena *arena, const Json *event) { // is nobody asked to any day of it but the one who asks
    const Json *days = members(json_get(event, OVER));
    for (const Json *d = days, *who = json_get(event, "participants"); ; who = d->type == J_OBJ ? json_get(jmap_json_patched(arena, event, d), "participants") : NULL, d = d->next) {
        for (const Json *p = members(who); p; p = p->next) if (guest_address(p) && !json_bool(json_get(p, "roles"), "owner", false) && !str_ieq(guest_address(p), json_str(event, "organizerCalendarAddress") ? mailto(json_str(event, "organizerCalendarAddress")) : NULL)) return false;
        if (!d) return true;
    }
}
// About a day that did not stand for itself until now that server writes no invitation but an addition (METHOD:ADD), and to who is asked to that day only the whole series as well. So first the
// day stands there as it was, without a word: this is the patch for that, NULL: there is none (1105). Not where the series changes too: then it tells of all of it. It is written also where the
// day stands: with the first change after an event was made that server lists its organiser a second time, takes that for a change of the series, and tells everybody of all of it
Json *jmap_days_stand(Arena *arena, const Json *now, const Json *patch) {
    if (!now || json_get(now, "version")) return NULL;
    const Json *there = json_get(now, OVER);
    Json *days = arena_alloc(arena, sizeof *days), *out = arena_alloc(arena, sizeof *out);
    *days = *out = (Json){.type = J_OBJ};
    if (!pure_days(now, patch) || nobody_yet(arena, now)) return NULL; // jmap_days_first
    for (const Json *p = members(patch); p; p = p->next) {
        const bool all = str_eq(p->key, OVER) && p->type == J_OBJ;
        for (const Json *d = all ? p->child : day_set(p); d; d = all ? d->next : NULL) {
            const char *id = all ? d->key : name_in(arena, d->key + sizeof OVER, strlen(d->key + sizeof OVER));
            const Json *has = members(json_get(there, id));
            if (is_null(members(d))) continue;
            if (!is_null(has)) { // it does already: once more, with the number that the next letter counts from, or a cancellation would come under an old one
                Json *day = arena_alloc(arena, sizeof *day);
                *day = (Json){.type = J_OBJ};
                for (const Json *x = has; x; x = x->next) if (!str_eq(x->key, "sequence")) put_last(arena, day, x, x->key);
                put_number(arena, day, days_number(now));
                put_last(arena, days, day_whole(arena, day, now), id);
                continue;
            }
            const Json at = {.type = J_STR, .str = id, .len = (int)strlen(id)}, *who = json_get(now, "participants");
            Json *day = arena_alloc(arena, sizeof *day);
            *day = (Json){.type = J_OBJ};
            put_last(arena, day, &at, "start");
            if (who) put_last(arena, day, who, "participants");
            put_number(arena, day, days_number(now));
            put_last(arena, days, day_whole(arena, day, now), id);
        }
    }
    if (!days->len) return NULL;
    if (!there) put_last(arena, out, days, OVER);
    else for (const Json *d = days->child; d; d = d->next) put_last(arena, out, d, path_of(arena, OVER, d->key));
    return out;
}
// To the very first who is asked to one day it writes of all of them, as soon as somebody stands in the series, be it only the one who asks. So he goes from there for that moment: what is taken out
// without a word, and `back`, which puts it there again. NULL: nothing to do
Json *jmap_days_first(Arena *arena, const Json *now, const Json *patch, Json **back) {
    static const char *const WHO[] = {"participants", "organizerCalendarAddress"};
    *back = NULL;
    if (!now || json_get(now, "version") || !pure_days(now, patch) || !nobody_yet(arena, now) || nobody_yet(arena, jmap_json_patched(arena, now, patch))) return NULL;
    Json *out = arena_alloc(arena, sizeof *out), *again = arena_alloc(arena, sizeof *again);
    *out = *again = (Json){.type = J_OBJ};
    for (int i = 0; i < COUNT(WHO); i++) if (!is_null(json_get(now, WHO[i]))) put_last(arena, out, &(Json){.type = J_NULL}, WHO[i]), put_last(arena, again, json_get(now, WHO[i]), WHO[i]);
    for (const Json *d = members(json_get(now, OVER)); d; d = d->next) { // a day of its own counts as well
        if (d->type != J_OBJ || (!json_get(d, WHO[0]) && !json_get(d, WHO[1]))) continue;
        const char *path = path_of(arena, OVER, d->key);
        put_last(arena, out, patched(arena, patched(arena, d, WHO[0], NULL), WHO[1], NULL), path);
        Json *who = arena_alloc(arena, sizeof *who);
        *who = (Json){.type = J_OBJ};
        for (int i = 0; i < COUNT(WHO); i++) if (!is_null(json_get(d, WHO[i]))) put_last(arena, who, json_get(d, WHO[i]), WHO[i]);
        put_last(arena, again, who, path);
    }
    *back = again;
    return out->len ? out : NULL;
}
// Somebody goes for a moment, so that a letter says the right thing, and that stands on the disk first. What comes back is added to what is there by then
Json *jmap_guests_off(Arena *arena, const Json *now, const Json *before) { // before: the patch that takes guests off some days (jmap_days_single)
    Json *out = arena_alloc(arena, sizeof *out);
    *out = (Json){.type = J_OBJ};
    for (const Json *d = members(before); d; d = d->next) {
        const Json *day = path_under(d->key, OVER) ? json_get(json_get(now, OVER), name_in(arena, d->key + sizeof OVER, strlen(d->key + sizeof OVER))) : NULL;
        Json *who = arena_alloc(arena, sizeof *who), *is = arena_alloc(arena, sizeof *is);
        *who = *is = (Json){.type = J_OBJ};
        for (const Json *p = day ? members(json_get(jmap_json_patched(arena, now, day), "participants")) : NULL; p; p = p->next) if (guest_address(p) && !guest_in(json_get(d, "participants"), guest_address(p))) put_last(arena, who, p, p->key);
        if (who->len) put_last(arena, is, who, "participants"), put_last(arena, out, is, d->key);
    }
    return out->len ? out : NULL;
}
static const Json *who_added(Arena *arena, const Json *there, const Json *back, bool *more) {
    Json *out = arena_alloc(arena, sizeof *out);
    *out = (Json){.type = J_OBJ};
    for (const Json *p = members(there); p; p = p->next) put_last(arena, out, p, p->key);
    for (const Json *p = members(back); p; p = p->next) {
        if (!guest_address(p) || guest_in(there, guest_address(p))) continue;
        const char *key = p->key;
        for (int i = 0; json_get(out, key); i++) key = arena_printf(arena, "b%d", i);
        put_last(arena, out, p, key), *more = true;
    }
    return out;
}
Json *jmap_back_patch(Arena *arena, const Json *now, const Json *back) { // NULL: they are all there
    Json *out = arena_alloc(arena, sizeof *out);
    *out = (Json){.type = J_OBJ};
    bool more = false;
    const Json *all = who_added(arena, json_get(now, "participants"), json_get(back, "participants"), &more);
    if (more) put_last(arena, out, all, "participants");
    if (json_get(back, "organizerCalendarAddress") && is_null(json_get(now, "organizerCalendarAddress"))) put_last(arena, out, json_get(back, "organizerCalendarAddress"), "organizerCalendarAddress");
    for (const Json *d = members(back); d; d = d->next) {
        const Json *day = path_under(d->key, OVER) ? json_get(json_get(now, OVER), name_in(arena, d->key + sizeof OVER, strlen(d->key + sizeof OVER))) : NULL;
        if (!day || day->type != J_OBJ || json_bool(day, "excluded", false)) continue; // that day is gone, or like all others by now
        bool his = false;
        const Json *who = who_added(arena, json_get(day, "participants") ? json_get(day, "participants") : all, json_get(d, "participants"), &his);
        if (his || (json_get(d, "participants") && !json_get(day, "participants"))) put_last(arena, out, who, arena_printf(arena, "%s/participants", d->key));
        if (json_get(d, "organizerCalendarAddress") && is_null(json_get(day, "organizerCalendarAddress"))) put_last(arena, out, json_get(d, "organizerCalendarAddress"), arena_printf(arena, "%s/organizerCalendarAddress", d->key));
    }
    return out->len ? out : NULL;
}
const Json *jmap_back_joined(Arena *arena, const Json *one, const Json *other) {
    Json *out = arena_alloc(arena, sizeof *out);
    bool more = false;
    *out = (Json){.type = J_OBJ};
    for (const Json *x = members(one); x; x = x->next) {
        const Json *y = json_get(other, x->key);
        if (!y || x->type != J_OBJ) { put_last(arena, out, x, x->key); continue; }
        if (str_eq(x->key, "participants")) { put_last(arena, out, who_added(arena, x, y, &more), x->key); continue; }
        Json *day = arena_alloc(arena, sizeof *day);
        *day = (Json){.type = J_OBJ};
        put_last(arena, day, who_added(arena, json_get(x, "participants"), json_get(y, "participants"), &more), "participants");
        const Json *org = json_get(x, "organizerCalendarAddress") ? json_get(x, "organizerCalendarAddress") : json_get(y, "organizerCalendarAddress");
        if (org) put_last(arena, day, org, "organizerCalendarAddress");
        put_last(arena, out, day, x->key);
    }
    for (const Json *y = members(other); y; y = y->next) if (!json_get(one, y->key)) put_last(arena, out, y, y->key);
    return out;
}
Json *jmap_off_again(Arena *arena, const Json *now, const Json *back) {
    Json *out = arena_alloc(arena, sizeof *out);
    *out = (Json){.type = J_OBJ};
    for (const Json *d = members(back); d; d = d->next) {
        const Json *day = path_under(d->key, OVER) ? json_get(json_get(now, OVER), name_in(arena, d->key + sizeof OVER, strlen(d->key + sizeof OVER))) : NULL;
        Json *who = arena_alloc(arena, sizeof *who);
        *who = (Json){.type = J_OBJ};
        bool his = false;
        if (!day || day->type != J_OBJ || json_bool(day, "excluded", false)) continue;
        for (const Json *p = members(json_get(jmap_json_patched(arena, now, day), "participants")); p; p = p->next)
            if (guest_address(p) && guest_in(json_get(d, "participants"), guest_address(p)) && !guest_in(json_get(now, "participants"), guest_address(p))) his = true; else put_last(arena, who, p, p->key);
        if (his) put_last(arena, out, who, arena_printf(arena, "%s/participants", d->key));
    }
    return out->len ? out : NULL;
}
static bool asked_anywhere(Arena *arena, const Json *event, const char *who) {
    if (guest_in(json_get(event, "participants"), who)) return true;
    for (const Json *d = members(json_get(event, OVER)); d; d = d->next) if (d->type == J_OBJ && !json_bool(d, "excluded", false) && guest_in(json_get(jmap_json_patched(arena, event, d), "participants"), who)) return true;
    return false;
}
typedef struct { Arena *arena; const Json *was, *end; bool any; } Last;
static bool passes(Last *l, const Json *p) { // asked now, and out again before anybody would have heard of it
    const char *who = guest_address(p);
    return who && !asked_anywhere(l->arena, l->was, who) && !asked_anywhere(l->arena, l->end, who);
}
static const Json *without_them(Last *l, const Json *o, bool day) { // day: o is one day, else an order or an event
    Json *out = arena_alloc(l->arena, sizeof *out);
    *out = (Json){.type = J_OBJ, .key = o->key};
    for (const Json *p = members(o); p; p = p->next) {
        const Json *is = p;
        if (path_under(p->key, "participants") && !strchr(p->key + sizeof "participants", '/') && passes(l, p)) { l->any = true; continue; }
        if (str_eq(p->key, "participants") && p->type == J_OBJ) {
            Json *who = arena_alloc(l->arena, sizeof *who);
            *who = (Json){.type = J_OBJ};
            for (const Json *q = members(p); q; q = q->next) if (passes(l, q)) l->any = true; else put_last(l->arena, who, q, q->key);
            is = who;
        } else if (!day && p->type == J_OBJ && str_eq(p->key, OVER)) {
            Json *all = arena_alloc(l->arena, sizeof *all);
            *all = (Json){.type = J_OBJ};
            for (const Json *q = members(p); q; q = q->next) put_last(l->arena, all, q->type == J_OBJ ? without_them(l, q, true) : q, q->key);
            is = all;
        } else if (!day && day_set(p)) is = without_them(l, p, true);
        put_last(l->arena, out, is, p->key);
    }
    return out;
}
Json *jmap_guests_last(Arena *arena, const Json *was, const Json *patch, const Json *end) {
    Last l = {arena, was, end, false};
    Json *out = (Json *)without_them(&l, patch, false);
    return l.any ? out : NULL;
}
Json *jmap_days_whole(Arena *arena, const Json *now, const Json *patch, bool told) {
    if (json_get(now, "version")) return (Json *)patch; // Stalwart 1 says so in each event, and does all this by itself
    const Json *whole = now ? jmap_json_patched(arena, now, patch) : patch;
    Json *out = arena_alloc(arena, sizeof *out);
    const int number = days_number(now);
    *out = (Json){.type = J_OBJ};
    for (const Json *p = members(patch); p; p = p->next) {
        const bool all = told && str_eq(p->key, OVER) && p->type == J_OBJ;
        if (!all && !(told && day_set(p))) { put_last(arena, out, p, p->key); continue; }
        Json *days = arena_alloc(arena, sizeof *days);
        *days = (Json){.type = J_OBJ};
        for (const Json *d = all ? p->child : p; d; d = all ? d->next : NULL) {
            const Json *is = day_whole(arena, d, whole), *has = json_get(json_get(now, OVER), all ? d->key : name_in(arena, d->key + sizeof OVER, strlen(d->key + sizeof OVER)));
            put_last(arena, all ? days : out, is, d->key);
            if (is == d || !now) continue;
            Json *last = (all ? days : out)->child;
            while (last->next) last = last->next;
            if (has && !json_get(is, "status") && alike(is, json_get(has, "sequence") ? patched(arena, has, "sequence", NULL) : has)) put_last(arena, last, &(Json){.type = J_STR, .str = "confirmed", .len = 9}, "status"); // it stands there as it is to be: something has to change, or nobody hears of it
            if (!json_get(d, "sequence")) put_number(arena, last, number);
        }
        if (all) put_last(arena, out, days, p->key);
    }
    const bool all_told = told && now && members(json_get(whole, "participants")) && !pure_days(now, patch);
    for (const Json *d = now ? members(json_get(now, OVER)) : NULL; d; d = d->next) {
        const char *day = path_of(arena, OVER, d->key);
        bool named = json_get(patch, OVER);
        for (const Json *p = members(patch); p && !named; p = p->next) named = str_eq(p->key, day) || path_under(p->key, day);
        if (all_told && !named && d->type == J_OBJ && members(d) && !json_bool(d, "excluded", false) && !json_get(d, "participants")) { // changed while nobody was asked: no guest would hear of it (seed 53013)
            Json *is = arena_alloc(arena, sizeof *is), *full;
            *is = (Json){.type = J_OBJ};
            for (const Json *x = d->child; x; x = x->next) {
                bool follows = str_eq(x->key, "sequence");
                for (int i = 0; i < COUNT(DAY_SAYS); i++) follows |= str_eq(x->key, DAY_SAYS[i]) && alike(x, json_get(now, x->key));
                if (!follows) put_last(arena, is, x, x->key);
            }
            put_last(arena, is, json_get(whole, "participants"), "participants");
            full = (Json *)day_whole(arena, is, whole);
            put_number(arena, full, number);
            put_last(arena, out, full, day);
            continue;
        }
        for (int i = 0; d->type == J_OBJ && i < COUNT(DAY_SAYS); i++) {
            const char *path = day, *own = arena_printf(arena, "%s/%s", path, DAY_SAYS[i]);
            const Json *was = json_get(now, DAY_SAYS[i]), *is = json_get(whole, DAY_SAYS[i]), *here = json_get(d, DAY_SAYS[i]);
            bool said = json_get(patch, OVER) || json_get(patch, path);
            for (const Json *p = members(patch); p && !said; p = p->next) said = str_eq(p->key, own) || path_under(p->key, own);
            if (!said && here && alike(here, was) && !alike(was, is)) put_last(arena, out, is ? is : &(Json){.type = J_NULL}, own);
        }
    }
    // Each day is counted by itself there, and a letter about all of them would be older than the last about one. Somebody else's meeting keeps the number that he gave it: that server counts what we
    // take out of it as well, and leaves the next version alone, as one that is older than ours
    if (told && now && !json_get(patch, "sequence")) put_number(arena, out, json_bool(now, "isOrigin", true) ? number + 1 : (int)CLAMP(json_int(now, "sequence", 0), 0, 1000000000));
    return out;
}
// Neither kind of Stalwart writes to anybody because of the link or the zone alone. So something changes with it that says nothing: that the event takes place, and it is so without saying (702)
static bool says_place(const Json *status) { return is_null(status) || (status->type == J_STR && str_eq(status->str, "confirmed")); }
static void place_said(Arena *arena, Json *o, const Json *was) {
    put_last(arena, o, is_null(was) ? &(Json){.type = J_STR, .str = "confirmed", .len = 9} : &(Json){.type = J_NULL}, "status");
}
static bool of_link(const char *key) { return str_eq(key, "timeZone") || str_starts(key, "links") || str_starts(key, "virtualLocations"); }
Json *jmap_unasked_kept(Arena *arena, const Json *now, const Json *patch, bool told) {
    const Json *who = NULL;
    for (const Json *p = members(json_get(now, "participants")); p && !who; p = p->next) if (nobody_asked(now, p)) who = p;
    if (!who || json_get(patch, "participants")) return (Json *)patch;
    Json *out = arena_alloc(arena, sizeof *out), roles = {.type = J_OBJ};
    *out = (Json){.type = J_OBJ};
    for (const Json *p = members(patch); p; p = p->next) put_last(arena, out, p, p->key);
    const char *path = path_of(arena, "participants", who->key);
    if (!told) { put_last(arena, out, &(Json){.type = J_STR, .str = "none", .len = 4}, arena_printf(arena, "%s/scheduleAgent", path)); return out; }
    if (json_get(who, "scheduleAgent")) put_last(arena, out, &(Json){.type = J_NULL}, arena_printf(arena, "%s/scheduleAgent", path));
    put_last(arena, &roles, &(Json){.type = J_BOOL, .b = true}, "owner");
    put_last(arena, &roles, &(Json){.type = J_BOOL, .b = true}, "attendee");
    put_last(arena, out, &roles, arena_printf(arena, "%s/roles", path));
    put_last(arena, out, &(Json){.type = J_STR, .str = "accepted", .len = 8}, arena_printf(arena, "%s/participationStatus", path));
    return out;
}
Json *jmap_link_told(Arena *arena, const Json *now, const Json *patch) {
    Json *out = arena_alloc(arena, sizeof *out);
    bool link = false;
    *out = (Json){.type = J_OBJ};
    for (const Json *p = members(patch); p; p = p->next) {
        link |= of_link(p->key);
        put_last(arena, out, p, p->key);
        const Json *has = day_set(p) ? json_get(json_get(now, OVER), name_in(arena, p->key + sizeof OVER, strlen(p->key + sizeof OVER))) : NULL;
        if (!day_set(p) || json_get(p, "status") || !says_place(json_get(has, "status"))) continue;
        if (alike(json_get(p, "links"), json_get(has, "links")) && alike(json_get(p, "virtualLocations"), json_get(has, "virtualLocations"))) continue;
        Json *last = out->child, *day = arena_alloc(arena, sizeof *day);
        while (last->next) last = last->next;
        *day = (Json){.type = J_OBJ};
        for (const Json *x = p->child; x; x = x->next) put_last(arena, day, x, x->key);
        if (is_null(json_get(has, "status"))) place_said(arena, day, NULL); // else it goes with the rest, for the day is written anew
        last->child = day->child, last->len = day->len;
    }
    if (link && !json_get(patch, "status") && says_place(json_get(now, "status"))) place_said(arena, out, json_get(now, "status"));
    return out;
}
// Where a guest answers by letter for one day that was like all others, Stalwart 0.15 writes under that day him and the organiser, and nobody else: the others were no guests of it any more, and
// heard nothing of what becomes of it. It writes when it did so, and no time of that day; who gives a day guests of its own, we or anybody, writes the time too. So until then the guests of the
// series were the guests of that day, and they are again (1108). A day that had its own before keeps what stands there, whoever it is: that server does not touch those (plain.py)
// NULL: nothing is wrong with it, or it is not certain who was asked
const Json *jmap_day_healed(Arena *arena, const Json *was, const Json *event, const Json *day) {
    const Json *all = json_get(event, "participants"), *here = json_get(day, "participants");
    if (json_get(event, "version") || !json_bool(event, "isOrigin", false) || !json_str(day, "updated") || json_get(day, "start") || is_null(members(all)) || is_null(members(here))) return NULL;
    const Json *own = json_get(json_get(was, "recurrenceOverrides"), day->key);
    if (json_get(own, "participants") && json_get(own, "start")) return NULL;
    for (const Json *q = members(here); q; q = q->next) if (guest_address(q) && !guest_in(all, guest_address(q))) return NULL; // he is asked to this day only, so it had a list of its own
    Json *who = arena_alloc(arena, sizeof *who), *out = arena_alloc(arena, sizeof *out);
    *who = *out = (Json){.type = J_OBJ};
    for (const Json *p = members(all); p; p = p->next) {
        const Json *said = guest_in(here, guest_address(p));
        put_last(arena, who, said && json_str(said, "participationStatus") ? patched(arena, p, "participationStatus", json_get(said, "participationStatus")) : p, p->key);
    }
    for (const Json *p = members(day); p; p = p->next) if (!str_eq(p->key, "updated")) put_last(arena, out, str_eq(p->key, "participants") ? who : p, p->key);
    return out;
}
// All of them move, and with that a day gets another name, under which a guest of that day only does not know it: he is taken off the old one first, by a letter of its own (1087). The order does
// that when it is made. But another computer may have written the day anew since, with him: so it is looked at once more, right before (seed 3006). NULL: there is nobody
Json *jmap_day_left(Arena *arena, const Json *now, const Json *patch) {
    if (!json_get(patch, "start") && !json_get(patch, "timeZone") && !json_get(patch, "showWithoutTime")) return NULL;
    const Json *whole = jmap_json_patched(arena, now, patch), *all = json_get(now, "participants");
    for (const Json *d = members(json_get(now, OVER)); d; d = d->next) {
        if (d->type != J_OBJ || json_bool(d, "excluded", false) || json_get(json_get(whole, OVER), d->key)) continue;
        Json *who = arena_alloc(arena, sizeof *who), *day = arena_alloc(arena, sizeof *day), *out = arena_alloc(arena, sizeof *out);
        *who = *day = *out = (Json){.type = J_OBJ};
        bool alone = false;
        for (const Json *p = members(json_get(jmap_json_patched(arena, now, d), "participants")); p; p = p->next) {
            bool his = guest_address(p) != NULL; // this day only
            for (const Json *q = members(all); q && his; q = q->next) his = !str_ieq(guest_address(q), guest_address(p));
            if (!his) put_last(arena, who, p, p->key);
            alone |= his && !str_eq(json_str(p, "participationStatus"), "declined");
        }
        if (!alone) continue;
        for (const Json *p = members(d); p; p = p->next) if (!str_eq(p->key, "participants") && !path_under(p->key, "participants") && !str_eq(p->key, "sequence")) put_last(arena, day, p, p->key);
        put_last(arena, day, who, "participants");
        put_last(arena, out, day, path_of(arena, OVER, d->key));
        return out;
    }
    return NULL;
}
// To who is asked to one day only Stalwart 0.15 writes of all of them as soon as something changes in the series. So the series goes without him: he is taken off that day without a word
// (`before`, NULL: he was not there yet), then the series is told, and `after` asks him to his day, by the letter that he is to have. now NULL: the patch is a new event. NULL: nothing to do
Json *jmap_days_single(Arena *arena, const Json *now, const Json *patch, Json **before, Json **after) {
    *before = *after = NULL;
    if (json_get(now, "version") || (now && pure_days(now, patch))) return NULL;
    const Json *whole = now ? jmap_json_patched(arena, now, patch) : patch, *all = json_get(whole, "participants");
    Json *out = arena_alloc(arena, sizeof *out), *was = arena_alloc(arena, sizeof *was), *then = arena_alloc(arena, sizeof *then);
    *out = *was = *then = (Json){.type = J_OBJ};
    for (const Json *p = members(patch); p; p = p->next) put_last(arena, out, p, p->key);
    for (const Json *d = members(json_get(whole, OVER)); d; d = d->next) {
        if (is_null(members(d)) || json_bool(d, "excluded", false)) continue;
        Json *who = arena_alloc(arena, sizeof *who), *less = arena_alloc(arena, sizeof *less);
        *who = *less = (Json){.type = J_OBJ};
        bool alone = false, there = false;
        const Json *old = json_get(json_get(now, OVER), d->key), *here = old && !json_bool(old, "excluded", false) ? json_get(jmap_json_patched(arena, now, old), "participants") : NULL;
        for (const Json *p = members(json_get(jmap_json_patched(arena, whole, d), "participants")); p; p = p->next) {
            bool his = guest_address(p) != NULL;
            for (const Json *q = members(all); q && his; q = q->next) his = !str_ieq(guest_address(q), guest_address(p));
            his &= !str_eq(json_str(p, "participationStatus"), "declined");
            if (!his) { put_last(arena, who, p, p->key); continue; }
            alone = true;
            for (const Json *q = members(here); q && !there; q = q->next) there = str_ieq(guest_address(q), guest_address(p));
        }
        if (!alone) continue;
        for (const Json *p = members(d); p; p = p->next) if (!str_eq(p->key, "participants") && !path_under(p->key, "participants")) put_last(arena, less, p, p->key);
        put_last(arena, less, who, "participants");
        const char *path = path_of(arena, OVER, d->key);
        put_last(arena, then, day_whole(arena, patched(arena, d, "sequence", NULL), whole), path); // it gets the number that is the last then
        if (there) { // as it is now, without him
            Json *day = arena_alloc(arena, sizeof *day), *others = arena_alloc(arena, sizeof *others);
            *day = *others = (Json){.type = J_OBJ};
            for (const Json *p = members(here); p; p = p->next) {
                bool his = guest_address(p) != NULL;
                for (const Json *q = members(who); q && his; q = q->next) his = !str_ieq(guest_address(q), guest_address(p));
                bool stays = false; // who goes with this very change hears so from the server
                for (const Json *q = members(json_get(jmap_json_patched(arena, whole, d), "participants")); q && his; q = q->next) stays |= str_ieq(guest_address(q), guest_address(p));
                if (!stays) put_last(arena, others, p, p->key);
            }
            for (const Json *p = members(old); p; p = p->next) if (!str_eq(p->key, "participants") && !path_under(p->key, "participants")) put_last(arena, day, p, p->key);
            put_last(arena, day, others, "participants");
            put_last(arena, was, day, path);
        }
        if (day_set(json_get(patch, path) ? json_get(patch, path) : &(Json){.type = J_NULL, .key = path})) {
            for (Json **x = &out->child; *x; x = &(*x)->next) if (str_eq((*x)->key, path)) { Json *n = arena_alloc(arena, sizeof *n); *n = *less; n->key = path; n->next = (*x)->next; *x = n; break; }
        } else if (json_get(json_get(patch, OVER), d->key)) {
            for (Json **x = &out->child; *x; x = &(*x)->next) if (str_eq((*x)->key, OVER)) { Json *n = arena_alloc(arena, sizeof *n), one = {.type = J_OBJ}; put_last(arena, &one, less, d->key); *n = *jmap_json_patched(arena, *x, &one); n->key = OVER; n->next = (*x)->next; *x = n; break; }
        }
    }
    if (!then->len) return NULL;
    if (was->len) *before = was;
    *after = then;
    return out;
}
// Several changes of one meeting that have waited go as one (988). What came of them in the end is what counts: a guest who was taken out and asked again is still asked,
Json *jmap_guest_again(Arena *arena, const Json *was, const Json *patch) {
    const Json *all = json_get(was, "participants");
    Json *out = arena_alloc(arena, sizeof *out);
    *out = (Json){.type = J_OBJ};
    for (const Json *p = members(patch); p; p = p->next) {
        const Json *again = NULL;
        bool twin = false;
        if (path_under(p->key, "participants") && !strchr(p->key + sizeof "participants", '/')) {
            const Json *goes = p->type == J_NULL ? json_get(all, name_in(arena, p->key + sizeof "participants", strlen(p->key + sizeof "participants"))) : NULL;
            for (const Json *q = members(patch); q; q = q->next) {
                if (q == p || !path_under(q->key, "participants") || strchr(q->key + sizeof "participants", '/')) continue;
                if (goes && q->type == J_OBJ && str_ieq(guest_address(q), guest_address(goes))) again = q;
                const Json *his = p->type == J_OBJ && q->type == J_NULL ? json_get(all, name_in(arena, q->key + sizeof "participants", strlen(q->key + sizeof "participants"))) : NULL;
                twin |= his && str_ieq(guest_address(his), guest_address(p));
            }
            if (again) {
                put_last(arena, out, &(Json){.type = J_STR, .str = "needs-action", .len = 12}, arena_printf(arena, "%s/participationStatus", p->key));
                if (json_get(again, "roles") && !alike(json_get(again, "roles"), json_get(goes, "roles")) && json_bool(json_get(again, "roles"), "optional", false) != json_bool(json_get(goes, "roles"), "optional", false)) put_last(arena, out, json_get(again, "roles"), arena_printf(arena, "%s/roles", p->key));
            }
        }
        if (!again && !twin) put_last(arena, out, p, p->key);
    }
    return out;
}
// and an answer stands where the time is again the one that it was given to: nobody is asked anew by a letter that never went
static bool same_time(const Json *a, const Json *b) {
    static const char *const WHEN[] = {"start", "duration", "timeZone", "showWithoutTime", "recurrenceRule"};
    for (int i = 0; i < COUNT(WHEN); i++) if (!alike(json_get(a, WHEN[i]), json_get(b, WHEN[i]))) return false;
    return true;
}
static const Json *day_of(Arena *arena, const Json *event, const char *id) { // as it is then: without what the server counts, and without the answers. NULL: there is none
    const Json *own = json_get(json_get(event, OVER), id);
    if (json_bool(own, "excluded", false)) return NULL;
    static const char *const DROP[] = {OVER, "recurrenceRule", "sequence", "updated", "created", "id", "status", "freeBusyStatus", "organizerCalendarAddress"};
    const Json at = {.type = J_STR, .str = id, .len = (int)strlen(id)}, *day = patched(arena, event, "start", &at);
    if (own) day = jmap_json_patched(arena, day, own);
    for (int i = 0; i < COUNT(DROP); i++) if (json_get(day, DROP[i])) day = patched(arena, day, DROP[i], NULL);
    Json *who = arena_alloc(arena, sizeof *who);
    *who = (Json){.type = J_OBJ};
    for (const Json *p = members(json_get(day, "participants")); p; p = p->next) if (guest_address(p)) put_last(arena, who, &(Json){.type = J_BOOL, .b = json_bool(json_get(p, "roles"), "optional", false)}, guest_address(p));
    return patched(arena, day, "participants", who);
}
// Has the series still that day? An answer may have waited while its organiser ended the series before it: as a day of its own it would stand in the calendar again
static bool day_stands(Arena *arena, const Json *event, const char *day) {
    const Json at = {.type = J_STR, .str = day, .len = (int)strlen(day)};
    CalEvent all = {0}, one = {0};
    i64 is;
    if (json_get(json_get(event, OVER), day)) return true;
    const bool can = jmap_event_from_json(event, &all, NULL, NULL) && jmap_event_from_json(patched(arena, event, "start", &at), &one, NULL, NULL);
    const bool stands = can && rrule_expand(&all, one.start, one.start + 1, &is, 1) == 1;
    event_clear(&all), event_clear(&one);
    return stands;
}
bool jmap_answer_meant(Arena *arena, const Json *event, const char *day, const i64 seen[4]) {
    if (day && !day_stands(arena, event, day)) return false;
    if (!seen[0] && !seen[2]) return true;
    if (day) {
        const Json at = {.type = J_STR, .str = day, .len = (int)strlen(day)}, *own = json_get(json_get(event, OVER), day);
        event = patched(arena, event, "start", &at);
        if (own && own->type == J_OBJ) event = jmap_json_patched(arena, event, own);
    }
    CalEvent e = {0};
    const bool can = jmap_event_from_json(event, &e, NULL, NULL);
    bool is = false; // one that cannot be read has no time that anybody has seen
    for (int i = 0; i < 4 && can; i += 2) is |= seen[i] && e.start == seen[i] && e.end == seen[i + 1];
    event_clear(&e);
    return is;
}
static bool takes_time(const Json *o) { return !str_eq(json_str(o, "freeBusyStatus"), "free"); }
// Stalwart 0.15 writes one letter to all guests of a series, and names a day in it to him as well who was taken off it: his own server puts it into his calendar again, without him (seed 53010)
const Json *jmap_days_mine(Arena *arena, const Json *event, bool (*mine)(const char *email, void *user), void *user) {
    const Json *is = event;
    if (json_bool(event, "isOrigin", true)) return event;
    for (const Json *d = members(json_get(event, OVER)), *all = json_get(event, "participants"); d; d = d->next) {
        bool asked[2] = {false, false};
        if (d->type != J_OBJ || json_bool(d, "excluded", false)) continue;
        for (int k = 0; k < 2; k++) for (const Json *p = members(k ? json_get(jmap_json_patched(arena, event, d), "participants") : all); p; p = p->next) asked[k] |= guest_address(p) && mine(guest_address(p), user);
        if (asked[0] && !asked[1]) is = patched(arena, is, arena_printf(arena, "%s", path_of(arena, OVER, d->key)), json_parse(arena, "{\"excluded\":true}", 17));
    }
    if (is == event) return event;
    Json *out = (Json *)is;
    out->next = NULL;
    return out;
}
bool jmap_order_there(Arena *arena, const Json *now, const Json *patch) { // an order whose answer was lost, or that came there twice: is it done? Then it was told, too
    const Json *whole = jmap_json_patched(arena, now, patch), *all[2] = {patched(arena, now, OVER, NULL), patched(arena, whole, OVER, NULL)};
    for (const Json *p = members(json_get(now, "participants")); p; p = p->next) if (nobody_asked(now, p)) return false; // they are to be asked with this
    if (!str_ieq(json_str(now, "organizerCalendarAddress"), json_str(whole, "organizerCalendarAddress")) && json_str(whole, "organizerCalendarAddress")) return false;
    if (!json_str(now, "start") || !json_str(whole, "start") || !same_time(now, whole) || takes_time(now) != takes_time(whole) || !alike(day_of(arena, all[0], json_str(now, "start")), day_of(arena, all[1], json_str(now, "start")))) return false;
    for (int k = 0; k < 2; k++)
        for (const Json *d = members(json_get(k ? whole : now, OVER)); d; d = d->next) {
            const Json *a = day_of(arena, now, d->key), *b = day_of(arena, whole, d->key);
            if (!a != !b || (a && !alike(a, b)) || takes_time(json_get(json_get(now, OVER), d->key)) != takes_time(json_get(json_get(whole, OVER), d->key))) return false;
        }
    return true;
}
static bool same_answers(const Json *a, const Json *b) {
    for (const Json *p = members(b); p; p = p->next) {
        const Json *q = guest_address(p) ? guest_in(a, guest_address(p)) : NULL;
        const char *x = json_str(p, "participationStatus"), *y = json_str(q, "participationStatus");
        if (q && !str_eq(x ? x : "needs-action", y ? y : "needs-action") && !json_bool(json_get(p, "roles"), "owner", false) && !json_bool(json_get(q, "roles"), "owner", false)) return false;
    }
    return true;
}
bool jmap_nothing_new(Arena *arena, const Json *now, const Json *patch) {
    if (!jmap_order_there(arena, now, patch)) return false;
    const Json *whole = jmap_json_patched(arena, now, patch);
    if (!same_answers(json_get(now, "participants"), json_get(whole, "participants"))) return false;
    for (const Json *d = members(json_get(whole, OVER)); d; d = d->next) {
        const Json *own = json_get(json_get(now, OVER), d->key);
        if (d->type == J_OBJ && !same_answers(json_get(own && own->type == J_OBJ ? jmap_json_patched(arena, now, own) : now, "participants"), json_get(jmap_json_patched(arena, whole, d), "participants"))) return false;
    }
    return true;
}
Json *jmap_answers_kept(Arena *arena, const Json *now, const Json *patch) {
    const Json *whole = jmap_json_patched(arena, now, patch), *there = json_get(now, OVER);
    const bool same = same_time(now, whole);
    Json *out = arena_alloc(arena, sizeof *out);
    *out = (Json){.type = J_OBJ};
    for (const Json *p = members(patch); p; p = p->next) {
        const size_t n = strlen(p->key), end = sizeof "/participationStatus" - 1;
        if (same && path_under(p->key, "participants") && n > end && !strcmp(p->key + n - end, "/participationStatus")) continue;
        if (str_eq(p->key, OVER) && p->type == J_OBJ && same) { // the first days that are changed there
            Json *days = arena_alloc(arena, sizeof *days);
            *days = (Json){.type = J_OBJ};
            for (const Json *d = p->child; d; d = d->next) {
                const Json *a = day_of(arena, now, d->key), *b = day_of(arena, whole, d->key);
                if (!a || !b || !alike(a, b)) put_last(arena, days, d, d->key);
            }
            if (days->len) put_last(arena, out, days, p->key);
            continue;
        }
        const bool day = path_under(p->key, OVER) && !strchr(p->key + sizeof OVER, '/');
        const char *id = day ? name_in(arena, p->key + sizeof OVER, strlen(p->key + sizeof OVER)) : NULL;
        if (day && p->type == J_NULL && !json_get(there, id)) continue;
        if (day_set(p)) {
            const Json *a = same ? day_of(arena, now, id) : NULL, *b = a ? day_of(arena, whole, id) : NULL;
            if (a && b && alike(a, b)) continue;
        }
        put_last(arena, out, p, p->key);
    }
    return out;
}
// That server writes an answer to all of them to the series only, and a day with a list of its own kept the old one. It follows where it said the same as the series did, and its time is the one
// that he answered for. was: the event before the answer came. NULL: nothing is new
static const Json *day_followed(Arena *arena, const Json *was, const Json *event, const Json *day) {
    const Json *who = json_get(day, "participants"), *at = json_get(day, "start"), *is = day;
    if (json_get(event, "version") || !json_bool(event, "isOrigin", false) || is_null(members(who)) || (at && !str_eq(at->str, day->key))) return NULL;
    if (json_get(day, "duration") && !alike(json_get(day, "duration"), json_get(event, "duration"))) return NULL;
    for (const Json *p = members(json_get(event, "participants")); p; p = p->next) {
        const char *said = json_str(p, "participationStatus"), *before = NULL;
        for (const Json *q = members(json_get(was, "participants")); q; q = q->next) if (guest_address(p) && str_ieq(guest_address(q), guest_address(p))) before = json_str(q, "participationStatus") ? json_str(q, "participationStatus") : "needs-action";
        bool asks = nobody_asked(event, p); // the organiser, whom that server lists twice, once without an answer
        for (const Json *q = members(json_get(event, "participants")); q && !asks; q = q->next) asks = json_bool(json_get(q, "roles"), "owner", false) && str_ieq(guest_address(q), guest_address(p));
        if (!said || !before || str_eq(said, before) || str_eq(said, "needs-action") || asks) continue;
        for (const Json *q = members(who); q; q = q->next)
            if (str_ieq(guest_address(q), guest_address(p)) && str_eq(json_str(q, "participationStatus") ? json_str(q, "participationStatus") : "needs-action", before))
                is = patched(arena, is, arena_printf(arena, "%s/participationStatus", path_of(arena, "participants", q->key)), json_get(p, "participationStatus"));
    }
    return is == day ? NULL : patched(arena, is, "updated", NULL);
}
// Stalwart 1 puts a guest who was taken off a day back there when a late answer of his comes, under a name of its own. Who is asked by somebody has a role, and he has none
static const Json *day_without(Arena *arena, const Json *event, const Json *day) {
    const Json *is = day;
    for (const Json *p = json_get(event, "version") && json_bool(event, "isOrigin", false) ? members(day) : NULL; p; p = p->next) {
        const char *who = path_under(p->key, "participants") && p->type == J_OBJ && !json_get(p, "roles") ? guest_address(p) : NULL;
        const Json *off = who ? guest_in(json_get(event, "participants"), who) : NULL;
        const Json *gone = off ? json_get(day, path_of(arena, "participants", off->key)) : NULL;
        if (!gone || (gone->type != J_NULL && (!guest_address(gone) || str_ieq(guest_address(gone), who)))) continue; // there is nothing under his name, or somebody else
        Json *less = arena_alloc(arena, sizeof *less);
        *less = (Json){.type = J_OBJ};
        for (const Json *q = members(is); q; q = q->next) if (!str_eq(q->key, p->key)) put_last(arena, less, q, q->key);
        is = less;
    }
    return is == day ? NULL : is;
}
Json *jmap_days_healed(Arena *arena, const Json *was, const Json *event) { // the patch for all of them, NULL: there is none. was NULL: nothing is known of before
    Json *out = NULL;
    for (const Json *d = members(json_get(event, OVER)); d; d = d->next) {
        const Json *is = d->type == J_OBJ ? jmap_day_healed(arena, was, event, d) : NULL;
        if (d->type == J_OBJ && !is && was) is = day_followed(arena, was, event, d);
        const Json *less = d->type == J_OBJ ? day_without(arena, event, d) : NULL;
        if (!is && !less) continue;
        if (!out) out = arena_alloc(arena, sizeof *out), *out = (Json){.type = J_OBJ};
        if (less) { put_last(arena, out, less, path_of(arena, OVER, d->key)); continue; }
        Json *day = arena_alloc(arena, sizeof *day);
        *day = *is;
        if (!json_get(is, "start")) put_last(arena, day, &(Json){.type = J_STR, .str = d->key, .len = (int)strlen(d->key)}, "start");
        put_last(arena, out, day_whole(arena, day, event), path_of(arena, OVER, d->key)); // all of it, or later letters name that day without a time
    }
    return out;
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
static void days_moved(Arena *a, Json *o, const CalEvent *was, const CalEvent *is) { // the changed days; the deleted ones are in the patch
    for (Json **x = &o->child; *x; x = &(*x)->next) {
        if (!str_eq((*x)->key, "recurrenceOverrides")) continue;
        for (Json **d = (*x)->type == J_OBJ ? &(*x)->child : NULL; d && *d;) {
            if ((is && !(is->rrule && *is->rrule)) || (*d)->type != J_OBJ || json_bool(*d, "excluded", false)) { *d = (*d)->next; (*x)->len--; continue; }
            if (is) {
                char t[24];
                write_local(t, event_shifted(was, was->start, is, is->start, jmap_event_occurrence(o, (*d)->key)), zone_name(is), is->all_day);
                (*d)->key = arena_strndup(a, t, strlen(t));
            }
            d = &(*d)->next;
        }
        if (!(*x)->len) { *x = (*x)->next; o->len--; }
        return;
    }
}
char *object_moved_json(const char *raw, const char *patch, const CalEvent *was, const CalEvent *is) {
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
    days_moved(&a, o, was, is);
    Buf b = {0};
    json_write(jmap_json_patched(&a, o, p), &b);
    arena_free(&a);
    return b.p;
}
static void files_small(Arena *a, Json *j) {
    for (Json *x = j->child; x; x = x->next) {
        if (x->type == J_STR && str_istarts(x->str, "data:")) x->str = arena_printf(a, "data:%016llx", (unsigned long long)hash_str(strchr(x->str, ',') ? strchr(x->str, ',') : x->str)), x->len = (int)strlen(x->str);
        else files_small(a, x);
    }
}
char *object_small_json(const char *raw) {
    Arena a = {0};
    char *bare = raw ? object_moved_json(raw, "{}", NULL, NULL) : NULL; // without what its server alone says
    Json *j = bare ? json_parse(&a, bare, strlen(bare)) : NULL;
    Buf b = {0};
    if (j && j->type == J_OBJ) files_small(&a, j), json_write(json_get(j, "recurrenceRules") || json_get(j, "replyTo") || json_get(j, "participants") ? jmap_event_new_style(&a, j) : j, &b); // in one tongue, whatever its server speaks
    arena_free(&a), free(bare);
    return b.p;
}
char *object_reaching_json(const char *now, const char *patch) {
    Arena a = {0};
    Json *is = json_parse(&a, now, strlen(now)), *p = json_parse(&a, patch, strlen(patch));
    const Json *then = jmap_json_patched(&a, is, p);
    JW w = {0};
    Strs had = {0};
    jw_obj(&w);
    for (const Json *x = p ? p->child : NULL; x; x = x->next) {
        const Json *at = is, *to = then;
        size_t end = 0;
        for (const char *s = x->key; ; s += strcspn(s, "/") + 1) { // as far as there is something, and one step more
            const size_t n = strcspn(s, "/");
            char *part = arena_strndup(&a, s, n), *q = part;
            for (const char *c = part; *c; c++) *q++ = *c == '~' && c[1] ? *++c == '1' ? '/' : '~' : *c;
            *q = 0;
            at = at && at->type == J_OBJ ? json_get(at, part) : NULL, to = to && to->type == J_OBJ ? json_get(to, part) : NULL;
            end = (size_t)(s - x->key) + n;
            if (!s[n] || !at || at->type != J_OBJ) break;
        }
        char *key = xstrndup(x->key, end);
        if (!jmap_strs_has(&had, key)) { jmap_strs_add(&had, key), jw_key(&w, key); if (to) put_json(&w, to); else jw_null(&w); }
        free(key);
    }
    jw_end_obj(&w);
    jmap_strs_free(&had), arena_free(&a);
    return w.b.p;
}
bool object_has_all(const char *is, const char *patch) {
    Arena a = {0};
    const Json *j = json_parse(&a, is, strlen(is)), *p = json_parse(&a, patch, strlen(patch));
    const Json *then = jmap_json_patched(&a, j, p);
    const bool all = alike(j, then);
    arena_free(&a);
    return all;
}
char *object_patched_json(const char *on, const char *patch) {
    Arena a = {0};
    Buf b = {0};
    json_write(jmap_json_patched(&a, json_parse(&a, on, strlen(on)), json_parse(&a, patch, strlen(patch))), &b);
    arena_free(&a);
    return b.p;
}
// ── A change by the names that the server has for the parts of an event ──
// There is more to a guest and to a link than is shown here, and others write there too: only what the person did goes out. An answer that has
// come meanwhile, a guest whom another computer has added, and the files beside a link stay as they are
static const Guest *guest_at(const CalEvent *e, const char *email) { for (int i = 0; i < e->guests.n; i++) if (str_ieq(e->guests.v[i].email, email)) return &e->guests.v[i]; return NULL; }
static void guests_step(JW *w, const Json *people, const CalEvent *old, const CalEvent *e) {
    for (const Json *p = people->child; p; p = p->next) {
        const char *who = guest_address(p);
        const Guest *x = guest_at(old, who), *y = guest_at(e, who);
        if (!x) continue;
        if (!y) { path_key(w, "participants", p->key, NULL); jw_null(w); continue; }
        if (!same_text(x->name, y->name)) { path_key(w, "participants", p->key, "name"); jw_str(w, y->name ? y->name : ""); }
        if (x->status != y->status) { path_key(w, "participants", p->key, "participationStatus"); jw_str(w, guest_status(y)); }
        if (x->optional == y->optional && x->organizer == y->organizer) continue;
        path_key(w, "participants", p->key, "roles"); // as a whole: not every server gives them back
        jw_obj(w);
        for (const Json *r = first(json_get(p, "roles")); r; r = r->next) if (!str_eq(r->key, "owner") && !str_eq(r->key, "optional") && !str_eq(r->key, "attendee")) jw_key(w, r->key), put_json(w, r);
        if (y->organizer) jw_kbool(w, "owner", true);
        jw_kbool(w, "attendee", true);
        if (y->optional) jw_kbool(w, "optional", true);
        jw_end_obj(w);
    }
    for (int i = 0; i < e->guests.n; i++) {
        const Guest *y = &e->guests.v[i];
        bool there = guest_at(old, y->email); // else somebody has taken him out since
        for (const Json *p = people->child; p && !there; p = p->next) there = str_ieq(guest_address(p), y->email);
        if (!there) fresh_key(w, "participants"), guest_to_json(w, y);
    }
}
static void link_step(JW *w, const Json *event, const char *was, const char *is) {
    const Json *calls = json_get(event, "virtualLocations"), *shown = shown_link(event);
    if (is && *is) {
        for (const Json *c = first(calls); c; c = c->next) if (was && str_eq(json_str(c, "uri"), was)) { path_key(w, "virtualLocations", c->key, "uri"); jw_str(w, is); return; }
        if (shown && was && str_eq(json_str(shown, "href"), was)) { path_key(w, "links", shown->key, "href"); jw_str(w, is); return; }
        fresh_key(w, "links");
        jw_obj(w); jw_kstr(w, "@type", "Link"); jw_kstr(w, "href", is); jw_end_obj(w);
        return;
    }
    for (const Json *c = first(calls); c; c = c->next) { path_key(w, "virtualLocations", c->key, NULL); jw_null(w); }
    for (const Json *l = first(json_get(event, "links")); l; l = l->next) if (a_page(l) || (l == shown && str_eq(json_str(l, "href"), was))) { path_key(w, "links", l->key, NULL); jw_null(w); }
}
char *event_patch_json(const char *raw, const CalEvent *e, const CalEvent *old, const char *calendar, const char *before) {
    char *json = event_to_json(e, old, calendar);
    Arena a = {0};
    const Json *o = raw ? json_parse(&a, raw, strlen(raw)) : NULL, *p = o ? json_parse(&a, json, strlen(json)) : NULL, *people = json_get(o, "participants");
    const bool guests = !is_null(first(people)) && old->guests.n && !is_null(json_get(p, "participants")), link = json_get(p, "links") != NULL;
    const Json *in = first(json_get(o, "calendarIds"));
    const bool several = in && in->next; // it lies in the calendar of somebody else, or in another one of ours, too: out of that it does not go
    if (guests || link || several) {
        const Guest *x = NULL, *y = NULL;
        for (int i = old->guests.n; i-- > 0;) if (old->guests.v[i].organizer) x = &old->guests.v[i];
        for (int i = e->guests.n; i-- > 0;) if (e->guests.v[i].organizer) y = &e->guests.v[i];
        JW w = {0};
        jw_obj(&w);
        for (const Json *c = p->child; c; c = c->next) {
            if (guests && str_eq(c->key, "participants")) guests_step(&w, people, old, e);
            else if (link && str_eq(c->key, "links")) link_step(&w, o, old->url, e->url);
            else if (several && str_eq(c->key, "calendarIds")) {
                if (str_eq(calendar, before)) continue;
                path_key(&w, "calendarIds", before, NULL); jw_null(&w);
                path_key(&w, "calendarIds", calendar, NULL); jw_bool(&w, true);
            }
            else if (!(guests && str_eq(c->key, "organizerCalendarAddress") && x && y && str_ieq(x->email, y->email))) jw_key(&w, c->key), put_json(&w, c);
        }
        jw_end_obj(&w);
        free(json);
        json = w.b.p;
    }
    arena_free(&a);
    return json;
}
static bool path_under(const char *path, const char *top) { size_t n = strlen(top); return !strncmp(path, top, n) && path[n] == '/'; }
// Who is asked for one day only, or anew for a day that has moved, stands in that day under a name of its own there, and the one that he has in the series may be crossed out in it. His answer
// goes to where he stands (982)
bool said_over(const char *list, i64 now) {
    long long until;
    for (const char *s = list; *s; s += strcspn(s, "\n"), s += *s == '\n') if (sscanf(s, "%*s %*s %*s %lld", &until) == 1 && until > now) return false;
    return true;
}
char *answer_patch_json(const Json *event, const char *day, const Json *say, bool (*me)(const char *email, void *user), void *user) {
    Arena a = {0};
    const Json *own = day ? json_get(json_get(event, "recurrenceOverrides"), day) : NULL, *all = json_get(own && own->type == J_OBJ ? jmap_json_patched(&a, event, own) : event, "participants"), *who = NULL;
    for (const Json *p = all && all->type == J_OBJ ? all->child : NULL; p && !who; p = p->next) if (guest_address(p) && me(guest_address(p), user)) who = p;
    JW w = {0};
    jw_obj(&w);
    const bool whole = day && !(own && own->type == J_OBJ); // the day is as the others there, and no path leads into what there is not: Stalwart 1 drops one that has no difference yet
    if (whole) {
        const Json *over = json_get(event, "recurrenceOverrides");
        const bool some = over && over->type == J_OBJ;
        Buf key = {0};
        buf_fmt(&key, some ? "recurrenceOverrides/%s" : "recurrenceOverrides", day);
        jw_key(&w, key.p); jw_obj(&w);
        if (!some) jw_key(&w, day), jw_obj(&w);
        for (const Json *x = who ? first(say) : NULL; x; x = x->next) {
            Buf v = {0};
            key.n = 0;
            buf_str(&key, "participants/"), path_word(&key, who->key), buf_fmt(&key, "/%s", x->key);
            json_write(x, &v);
            jw_key(&w, key.p); jw_raw(&w, v.p);
            buf_free(&v);
        }
        if (!some) jw_end_obj(&w);
        jw_end_obj(&w);
        buf_free(&key);
    }
    for (const Json *x = who && !whole ? first(say) : NULL; x; x = x->next) {
        Buf name = {0}, key = {0}, v = {0};
        buf_str(&name, "participants/");
        path_word(&name, who->key);
        const Json *there = json_get(own, name.p); // all of him, as one name in what is different on that day
        if (day) buf_fmt(&key, "recurrenceOverrides/%s/", day);
        if (day && there && there->type == J_OBJ) path_word(&key, name.p), buf_fmt(&key, "/%s", x->key);
        else if (day && !json_get(json_get(own, "participants"), who->key)) buf_fmt(&name, "/%s", x->key), path_word(&key, name.p); // one name in it, which need not be there yet
        else buf_fmt(&key, "%s/%s", name.p, x->key);
        json_write(x, &v);
        jw_key(&w, key.p); jw_raw(&w, v.p);
        buf_free(&name); buf_free(&key); buf_free(&v);
    }
    jw_end_obj(&w);
    arena_free(&a);
    if (!who) buf_free(&w.b);
    return who ? w.b.p : NULL;
}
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
