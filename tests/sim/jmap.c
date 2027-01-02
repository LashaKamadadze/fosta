// A small JMAP server: sessions, mailboxes, letters, sending, uploads and push, as far as the program asks for them when it
// writes and sends. How the answers have to look was taken from the traffic with Stalwart 0.15.5 and 1.3.2; compare.py
// asks all three the same. Every letter is kept as RFC 5322 text and read from that, as real servers do it.
#include "jmap.h"
#include "js.h"
#include <strings.h>
#include <time.h>

static Server *at_; // whom this request is for: W->server, or W->far
#define S (at_ ? at_ : W->server)
#define ACCOUNT "b"
#define SHARED "s" // what somebody shares with ana, W->far where it is no server of its own
static const struct { const char *name, *role; } BOXES[] = {{"Inbox", "inbox"}, {"Deleted Items", "trash"}, {"Junk Mail", "junk"}, {"Drafts", "drafts"}, {"Sent Items", "sent"}};
void server_new(void) {
    at_ = NULL;
    W->server = w_alloc(sizeof *S);
    for (int i = 0; i < COUNT(BOXES); i++) w_push(&S->boxes, ((Mbox){w_dup(BOXES[i].name), w_dup(BOXES[i].role)}));
    S->seq = 4;
    for (int i = 0; i < COUNT(S->at); i++) S->at[i] = i == S_BOX || i == S_MAIL ? 4 : 0;
}
void server_far(bool shared) {
    Server *first = W->server;
    server_new();
    W->far = W->server, W->server = first;
    W->far->shared = shared, W->far->style = first->style;
}

// ── Names of things ─────────────────────────────────────────────
static const char *fmt(const char *f, long long v) { char *s = js_mem(32); snprintf(s, 32, f, v); return s; }
static const char *mail_id(int i) { return fmt("m%lldaaaa", i); }
static const char *box_id(int i) { return fmt("%c", 'a' + i); }
static int number(const char *s, char first) { return s && *s == first && s[1] >= '0' && s[1] <= '9' ? atoi(s + 1) : -1; }
static Mail *mail_of(const char *id) { int i = number(id, 'm'); return i > 0 && i <= S->mails.n && !S->mails.v[i - 1].gone && !strcmp(id, mail_id(i)) ? &S->mails.v[i - 1] : NULL; }
static int box_of(const char *id) { return id && id[0] >= 'a' && id[0] - 'a' < S->boxes.n && !id[1] ? id[0] - 'a' : -1; }
static Sub *sub_of(const char *id) { int i = number(id, 'q'); return i > 0 && i <= S->subs.n && !S->subs.v[i - 1].gone ? &S->subs.v[i - 1] : NULL; }
static const char *state(int t) { return S->at[t] ? fmt("s%lld", (long long)S->at[t]) : "n"; }
static void iso(Buf *b, i64 t) { char s[24]; time_iso(s, t); js_str(b, s); }
static i64 wall(void) { return (W->now + W->wall) / SECOND; }

// ── Changes, and who is told of them ────────────────────────────
static void tell(u32 types) {
    for (int i = 0; i < W->wires.n; i++) {
        Wire *w = W->wires.v[i];
        if (!w->stream || w->told || w->far != (S == W->far)) continue;
        w->owed |= types;
        if (!w->pushing) w->pushing = true, due_add(W->now + 50 * 1000000, EV_PUSH, w->id, 0, NULL);
    }
}
static void change(u32 types) {
    S->seq += 4;
    for (int i = 0; i < COUNT(S->at); i++) if (types & 1u << i) S->at[i] = S->seq;
    tell(types);
}
bool mail_has(const Mail *m, const char *k) { for (int i = 0; i < m->n_kw; i++) if (!strcasecmp(m->kw[i], k)) return true; return false; }
static void keyword(Mail *m, const char *k, bool on) {
    for (int i = 0; i < m->n_kw; i++) if (!strcasecmp(m->kw[i], k)) { if (!on) w_free(m->kw[i]), m->kw[i] = m->kw[--m->n_kw]; return; }
    if (!on) return;
    m->kw = w_grow(m->kw, (size_t)(m->n_kw + 1) * sizeof *m->kw);
    m->kw[m->n_kw++] = w_dup(k);
}

// ── Reading a letter ────────────────────────────────────────────
typedef struct { const char *head, *body; size_t hn, n; char *type, *whole, *name, *cid; const char *disposition; bool multi; int no; } Part;
static char *header_in(const char *p, size_t n, const char *name) {
    size_t k = strlen(name);
    for (const char *end = p + n, *l = p; l < end;) {
        const char *e = l;
        do { e = memchr(e, '\n', (size_t)(end - e)); e = e ? e + 1 : end; } while (e < end && (*e == ' ' || *e == '\t'));
        if ((size_t)(e - l) > k && l[k] == ':' && !strncasecmp(l, name, k)) {
            size_t len = (size_t)(e - l) - k - 1;
            while (len && (l[k + len] == '\n' || l[k + len] == '\r')) len--;
            char *s = js_mem(len + 1);
            memcpy(s, l + k + 1, len);
            return s;
        }
        l = e;
    }
    return NULL;
}
static char *folded_out(char *s) { char *w = s; for (char *p = s; p && *p; p++) if (*p != '\r' && *p != '\n') *w++ = *p; if (w) *w = 0; return s; }
static char *trim(char *s) { if (!s) return NULL; while (*s == ' ' || *s == '\t') s++; size_t n = strlen(s); while (n && strchr(" \t", s[n - 1])) s[--n] = 0; return s; }
static char *param(const char *v, const char *name) { // of a Content-Type or Content-Disposition
    size_t k = strlen(name);
    for (const char *p = v; p && (p = strchr(p, ';'));) {
        p += 1 + strspn(p + 1, " \t\r\n");
        if (strncasecmp(p, name, k) || p[k] != '=') continue;
        p += k + 1;
        bool q = *p == '"';
        size_t n = q ? strcspn(++p, "\"") : strcspn(p, "; \t\r\n");
        char *s = js_mem(n + 1);
        memcpy(s, p, n);
        return s;
    }
    return NULL;
}
static size_t head_end(const char *p, size_t n) { const char *e = memmem(p, n, "\r\n\r\n", 4); if (e) return (size_t)(e - p) + 4; e = memmem(p, n, "\n\n", 2); return e ? (size_t)(e - p) + 2 : n; }
typedef struct { Part v[40]; int n; } Parts;
static void parts_in(Parts *all, const char *p, size_t n, int deep) {
    if (all->n >= COUNT(all->v)) return;
    Part *t = &all->v[all->n++];
    size_t h = head_end(p, n);
    *t = (Part){.head = p, .hn = h, .body = p + h, .n = n - h, .no = all->n - 1};
    char *type = trim(folded_out(header_in(p, h, "Content-Type"))), *disp = trim(folded_out(header_in(p, h, "Content-Disposition")));
    t->whole = type ? type : (char *)"text/plain";
    size_t k = strcspn(t->whole, "; \t");
    t->type = js_mem(k + 1);
    for (size_t i = 0; i < k; i++) t->type[i] = (char)(t->whole[i] >= 'A' && t->whole[i] <= 'Z' ? t->whole[i] + 32 : t->whole[i]);
    t->disposition = !disp ? NULL : !strncasecmp(disp, "attachment", 10) ? "attachment" : "inline";
    t->name = disp && param(disp, "filename") ? param(disp, "filename") : param(t->whole, "name");
    char *cid = trim(folded_out(header_in(p, h, "Content-ID")));
    if (cid) { size_t a = strspn(cid, "<"), l = strcspn(cid + a, ">"); t->cid = js_mem(l + 1); memcpy(t->cid, cid + a, l); }
    char *b = str_starts(t->type, "multipart/") ? param(t->whole, "boundary") : NULL;
    if (!b || deep > 8) return;
    t->multi = true;
    char *line = js_mem(strlen(b) + 3);
    sprintf(line, "--%s", b);
    const char *end = p + n, *at = memmem(t->body, t->n, line, strlen(line));
    while (at) {
        const char *start = memchr(at, '\n', (size_t)(end - at));
        if (!start || !strncmp(at + strlen(line), "--", 2)) return;
        start++;
        const char *next = memmem(start, (size_t)(end - start), line, strlen(line));
        size_t len = (size_t)((next ? next : end) - start);
        if (next && len && start[len - 1] == '\n') len--;
        if (next && len && start[len - 1] == '\r') len--;
        parts_in(all, start, len, deep + 1);
        at = next;
    }
}
static int hexit(char c) { return hex_value(c); }
static void decoded(const Part *t, Buf *out) {
    const char *enc = trim(folded_out(header_in(t->head, t->hn, "Content-Transfer-Encoding")));
    if (enc && !strcasecmp(enc, "base64")) {
        u32 v = 0; int bits = 0;
        for (size_t i = 0; i < t->n; i++) {
            const char *a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/", *at = t->body[i] ? strchr(a, t->body[i]) : NULL;
            if (!at) continue;
            v = v << 6 | (u32)(at - a), bits += 6;
            if (bits >= 8) bits -= 8, buf_ch(out, (char)(v >> bits & 255));
        }
    } else if (enc && !strcasecmp(enc, "quoted-printable")) {
        for (size_t i = 0; i < t->n; i++) {
            if (t->body[i] != '=') { buf_ch(out, t->body[i]); continue; }
            if (i + 2 < t->n && hexit(t->body[i + 1]) >= 0 && hexit(t->body[i + 2]) >= 0) buf_ch(out, (char)(hexit(t->body[i + 1]) * 16 + hexit(t->body[i + 2]))), i += 2;
            else { while (i + 1 < t->n && t->body[i + 1] != '\n') i++; i++; }
        }
    } else buf_add(out, t->body, t->n);
}
static void letter_parts(const Mail *m, Parts *all) { all->n = 0; parts_in(all, (const char *)m->raw.p, m->raw.n, 0); }
static bool is_text(const Part *t) { return !t->multi && (str_eq(t->type, "text/plain") || str_eq(t->type, "text/html")) && !str_eq(t->disposition, "attachment"); }
static bool is_file(const Part *t) { return !t->multi && !is_text(t); }
void mail_words(const Bytes *raw, Buf *out) {
    static Parts all;
    all.n = 0;
    parts_in(&all, (const char *)raw->p, raw->n, 0);
    for (int i = 0; i < all.n; i++) if (!all.v[i].multi) decoded(&all.v[i], out), buf_ch(out, '\n');
}
char *mail_header(const Bytes *raw, const char *name) { char *s = trim(folded_out(header_in((const char *)raw->p, head_end((const char *)raw->p, raw->n), name))); return s ? xstrdup(s) : NULL; }

// ── Addresses and ids of messages, from the header and back ─────
static void addresses(Buf *b, const char *v) { // `"Ana Test" <ana@x>, b@x`
    int n = 0;
    if (!v) { buf_str(b, "null"); return; }
    buf_ch(b, '[');
    for (const char *p = v; *(p += strspn(p, " \t,"));) {
        char name[200] = "", mail[200] = "";
        size_t k = 0;
        if (*p == '"') { for (p++; *p && *p != '"' && k < sizeof name - 1; p++) { if (*p == '\\' && p[1]) p++; name[k++] = *p; } if (*p) p++; }
        else while (*p && *p != '<' && *p != ',' && k < sizeof name - 1) name[k++] = *p++;
        name[k] = 0;
        p += strspn(p, " \t");
        if (*p == '<') { k = strcspn(++p, ">"); snprintf(mail, sizeof mail, "%.*s", (int)k, p); p += k; if (*p) p++; }
        else snprintf(mail, sizeof mail, "%s", trim(name)), *name = 0;
        buf_str(b, n++ ? ",{\"name\":" : "{\"name\":");
        js_str(b, *trim(name) ? trim(name) : NULL);
        buf_str(b, ",\"email\":"), js_str(b, mail), buf_ch(b, '}');
    }
    buf_ch(b, ']');
}
static void ids(Buf *b, const char *v) {
    int n = 0;
    if (!v) { buf_str(b, "null"); return; }
    buf_ch(b, '[');
    for (const char *p = v; (p = strchr(p, '<')); p++) { size_t k = strcspn(p + 1, ">"); if (n++) buf_ch(b, ','); js_strn(b, p + 1, k); }
    buf_ch(b, ']');
}
static void head_people(Buf *o, const char *name, const J *list) {
    if (!list || list->t != 'a' || !list->len) return;
    buf_fmt(o, "%s: ", name);
    for (const J *a = list->kid; a; a = a->next) {
        const char *n = js_s(a, "name");
        if (a != list->kid) buf_str(o, ", ");
        if (n && *n) { buf_ch(o, '"'); for (const char *c = n; *c; c++) { if (*c == '"' || *c == '\\') buf_ch(o, '\\'); if ((u8)*c >= 32) buf_ch(o, *c); } buf_str(o, "\" "); }
        buf_fmt(o, "<%s>", js_s(a, "email") ? js_s(a, "email") : "");
    }
    buf_str(o, "\r\n");
}
static void head_ids(Buf *o, const char *name, const J *list) {
    if (!list || list->t != 'a' || !list->len) return;
    buf_fmt(o, "%s:", name);
    for (const J *a = list->kid; a; a = a->next) buf_fmt(o, " <%s>", a->t == 's' ? a->s : "");
    buf_str(o, "\r\n");
}

// ── Making a letter ─────────────────────────────────────────────
enum { FAR = 1000000 }; // where both accounts are in one session their files have different names
static int blob_no(int id) { return W->far && W->far->shared && S == W->far ? id + FAR : id; }
static const Bytes *blob_of(const char *id, Buf *made) { // an upload, a letter, or a part of one: "p<letter>-<part>"
    int i = number(id, 'u'), part;
    Server *const was = at_;
    if (id && *id && W->far && W->far->shared && S == W->far && atoi(id + 1) < FAR) { // one of the other account in this session. Files that were uploaded into this one are not found again, as with 0.15
        at_ = W->server;
        const Bytes *b = blob_of(id, made);
        at_ = was;
        return b;
    }
    if (id && *id && W->far && W->far->shared && atoi(id + 1) >= FAR) {
        if (*id != 'r' || atoi(id + 1) - FAR > W->far->mails.n) return NULL;
        const Mail *m = &W->far->mails.v[atoi(id + 1) - FAR - 1];
        return m->gone ? NULL : &m->raw;
    }
    if (i > 0 && i <= S->blobs.n) return S->forgets && S->blobs.v[i - 1].at + S->forgets < W->now ? NULL : &S->blobs.v[i - 1].data;
    i = number(id, 'r');
    if (i > 0 && i <= S->mails.n && !S->mails.v[i - 1].gone) return &S->mails.v[i - 1].raw;
    if (id && sscanf(id, "p%d-%d", &i, &part) == 2 && i > 0 && i <= S->mails.n && !S->mails.v[i - 1].gone) {
        static Parts all;
        static Bytes out;
        letter_parts(&S->mails.v[i - 1], &all);
        if (part < 0 || part >= all.n) return NULL;
        decoded(&all.v[part], made);
        out = (Bytes){(u8 *)made->p, made->n, made->cap};
        return &out;
    }
    return NULL;
}
static bool body_write(Buf *o, const J *create, const J *part, int *no, const char **lost) {
    const char *type = js_s(part, "type");
    if (!type) type = "text/plain";
    if (str_starts(type, "multipart/")) {
        int mine = ++*no;
        buf_fmt(o, "Content-Type: %s; boundary=\"b%d_%llx\"\r\n\r\n", type, mine, (unsigned long long)S->seq);
        const J *kids = js_get(part, "subParts");
        for (const J *k = kids ? kids->kid : NULL; k; k = k->next) {
            buf_fmt(o, "--b%d_%llx\r\n", mine, (unsigned long long)S->seq);
            if (!body_write(o, create, k, no, lost)) return false;
            buf_str(o, "\r\n");
        }
        buf_fmt(o, "--b%d_%llx--\r\n", mine, (unsigned long long)S->seq);
        return true;
    }
    const char *id = js_s(part, "partId"), *blob = js_s(part, "blobId"), *name = js_s(part, "name"), *cid = js_s(part, "cid"), *disp = js_s(part, "disposition");
    Buf made = {0};
    if (blob) {
        const Bytes *data = blob_of(blob, &made);
        if (!data) { *lost = blob; return false; }
        buf_fmt(o, "Content-Type: %s", type);
        if (name) buf_fmt(o, "; name=\"%s\"", name);
        buf_fmt(o, "\r\nContent-Disposition: %s", disp ? disp : "attachment");
        if (name) buf_fmt(o, "; filename=\"%s\"", name);
        if (cid) buf_fmt(o, "\r\nContent-ID: <%s>", cid);
        buf_str(o, "\r\nContent-Transfer-Encoding: base64\r\n\r\n");
        static const char a[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (size_t i = 0; i < data->n; i += 3) {
            u32 v = (u32)data->p[i] << 16 | (i + 1 < data->n ? (u32)data->p[i + 1] << 8 : 0) | (i + 2 < data->n ? data->p[i + 2] : 0);
            char q[4] = {a[v >> 18], a[v >> 12 & 63], i + 1 < data->n ? a[v >> 6 & 63] : '=', i + 2 < data->n ? a[v & 63] : '='};
            buf_add(o, q, 4);
            if (i % 57 == 54) buf_str(o, "\r\n");
        }
        buf_free(&made);
        return true;
    }
    const char *v = js_s(js_get(js_get(create, "bodyValues"), id ? id : ""), "value");
    buf_fmt(o, "Content-Type: %s; charset=\"utf-8\"\r\nContent-Transfer-Encoding: 8bit\r\n\r\n%s", type, v ? v : "");
    return true;
}
static void letter_write(Buf *o, const J *c) { // the head
    head_people(o, "From", js_get(c, "from")); head_people(o, "To", js_get(c, "to")); head_people(o, "Cc", js_get(c, "cc")); head_people(o, "Bcc", js_get(c, "bcc")); head_people(o, "Reply-To", js_get(c, "replyTo"));
    buf_fmt(o, "Subject: %s\r\n", js_s(c, "subject") ? js_s(c, "subject") : "");
    head_ids(o, "Message-ID", js_get(c, "messageId")); head_ids(o, "In-Reply-To", js_get(c, "inReplyTo")); head_ids(o, "References", js_get(c, "references"));
    time_t t = js_s(c, "sentAt") ? (time_t)time_parse_iso(js_s(c, "sentAt")) : (time_t)wall();
    struct tm tm;
    char at[60];
    gmtime_r(&t, &tm);
    strftime(at, sizeof at, "%a, %d %b %Y %H:%M:%S +0000", &tm);
    buf_fmt(o, "Date: %s\r\n", at);
    for (const J *k = c->kid; k; k = k->next) if (str_starts(k->key, "header:") && k->t == 's') buf_fmt(o, "%.*s:%s%s\r\n", (int)strcspn(k->key + 7, ":"), k->key + 7, *k->s == ' ' ? "" : " ", k->s);
    buf_str(o, "MIME-Version: 1.0\r\n");
}
static int thread_for(const Bytes *raw) {
    static const char *const lists[] = {"In-Reply-To", "References"};
    for (int l = 0; l < 2; l++) {
        char *v = mail_header(raw, lists[l]);
        for (int i = 0; v && i < S->mails.n; i++) {
            char *id = S->mails.v[i].gone ? NULL : mail_header(&S->mails.v[i].raw, "Message-ID");
            bool is = id && *id && strstr(v, id);
            free(id);
            if (is) { free(v); return S->mails.v[i].thread; }
        }
        free(v);
    }
    return ++S->threads;
}
static const char *part_name(const Mail *m) { for (int i = 0; i < m->n_kw; i++) if (!strncmp(m->kw[i], "fosta-part-", 11)) return m->kw[i]; return ""; }
static const J *replaced; // what the same Email/set destroys
static Mail *mail_add(const void *raw, size_t n, u32 boxes, const J *keywords, const char *received) {
    Mail m = {.id = S->mails.n + 1, .boxes = boxes, .received = received ? time_parse_iso(received) : wall()};
    bytes_set(&m.raw, raw, n);
    m.thread = thread_for(&m.raw);
    for (const J *k = keywords ? keywords->kid : NULL; k; k = k->next) if (k->t == 'T') keyword(&m, k->key, true);
    change(1u << S_BOX | 1u << S_MAIL | 1u << S_THREAD);
    m.made = m.changed = S->seq, m.late = S->alone, m.born = W->now;
    char *name = mail_header(&m.raw, "Message-ID");
    for (int i = 0; i < S->mails.n && name && !S->alone && mail_has(&m, "$draft"); i++) { // was there one of that name already when the program looked last?
        const Mail *o = &S->mails.v[i];
        char *other = o->gone || !mail_has(o, "$draft") || o->born > S->looked ? NULL : mail_header(&o->raw, "Message-ID");
        bool goes = false; // in the same request: one takes the place of the other
        for (const J *x = replaced ? replaced->kid : NULL; x && !goes; x = x->next) goes = x->t == 's' && str_eq(x->s, mail_id(o->id));
        if (!goes && other && !strcmp(other, name) && !strcmp(part_name(o), part_name(&m))) person_twice(o->id, (double)(W->now - o->born) / 1e9);
        free(other);
    }
    free(name);
    w_push(&S->mails, m);
    return &S->mails.v[S->mails.n - 1];
}
void server_letter(bool far, const void *raw, size_t n, int box) { js_reset(); at_ = far ? W->far : W->server; mail_add(raw, n, 1u << box, NULL, NULL); at_ = NULL; }
void server_post(int n) { // letters from somebody else
    js_reset();
    for (int i = 0; i < n; i++) {
        Buf b = {0};
        buf_fmt(&b, "From: Beka Test <beka@example.org>\r\nTo: ana@example.org\r\nSubject: News %d\r\nDate: Tue, 29 Dec 2026 0%d:15:00 +0000\r\nMessage-ID: <news%d@example.org>\r\nContent-Type: text/plain; charset=utf-8\r\n\r\nHello Ana, this is letter %d.\r\n", i + 1, i % 8, i + 1, i + 1);
        mail_add(b.p, b.n, 1, NULL, NULL);
        buf_free(&b);
    }
}

// ── What is asked about a letter ────────────────────────────────
static void part_json(Buf *b, const Mail *m, const Part *t, const J *props) {
    static const char *const all[] = {"partId", "blobId", "size", "name", "type", "charset", "disposition", "cid", "language", "location"};
    int n = 0;
    buf_ch(b, '{');
    for (int i = 0; i < (props ? props->len : COUNT(all)); i++) {
        const J *p = props ? props->kid : NULL;
        for (int k = 0; p && k < i; k++) p = p->next;
        const char *want = p ? p->s : all[i];
        if (n++) buf_ch(b, ',');
        js_str(b, want), buf_ch(b, ':');
        if (str_eq(want, "partId")) js_str(b, fmt("%lld", t->no));
        else if (str_eq(want, "blobId")) { char id[40]; snprintf(id, sizeof id, "p%d-%d", blob_no(m->id), t->no); js_str(b, id); }
        else if (str_eq(want, "size")) { Buf d = {0}; decoded(t, &d); buf_fmt(b, "%zu", d.n); buf_free(&d); }
        else if (str_eq(want, "name")) js_str(b, t->name);
        else if (str_eq(want, "type")) js_str(b, t->type);
        else if (str_eq(want, "charset")) js_str(b, str_starts(t->type, "text/") ? param(t->whole, "charset") ? param(t->whole, "charset") : "us-ascii" : NULL);
        else if (str_eq(want, "disposition")) js_str(b, t->disposition);
        else if (str_eq(want, "cid")) js_str(b, t->cid);
        else if (str_starts(want, "header:")) js_str(b, header_in(t->head, t->hn, want + 7));
        else buf_str(b, "null");
    }
    buf_ch(b, '}');
}
static void part_list(Buf *b, const Mail *m, const Parts *all, const J *props, int what) { // 0 text, 1 HTML, 2 files
    int n = 0;
    bool html = false, plain = false;
    for (int i = 0; i < all->n; i++) html |= is_text(&all->v[i]) && str_eq(all->v[i].type, "text/html"), plain |= is_text(&all->v[i]) && str_eq(all->v[i].type, "text/plain");
    buf_ch(b, '[');
    for (int i = 0; i < all->n; i++) {
        const Part *t = &all->v[i];
        const char *want = what == 0 ? plain ? "text/plain" : "text/html" : html ? "text/html" : "text/plain";
        if (what == 2 ? !is_file(t) : !is_text(t) || !str_eq(t->type, want)) continue;
        if (n++) buf_ch(b, ',');
        part_json(b, m, t, props);
    }
    buf_ch(b, ']');
}
static void preview(Buf *b, const Parts *all) {
    for (int i = 0; i < all->n; i++) if (is_text(&all->v[i]) && str_eq(all->v[i].type, "text/plain")) {
        Buf d = {0};
        decoded(&all->v[i], &d);
        for (size_t k = 0; k < d.n; k++) if (d.p[k] == '\n' || d.p[k] == '\r') d.p[k] = ' ';
        size_t n = MIN(d.n, 256);
        while (n && n < d.n && ((u8)d.p[n] & 0xC0) == 0x80) n--;
        js_strn(b, d.p ? d.p : "", n);
        buf_free(&d);
        return;
    }
    buf_str(b, "\"\"");
}
static const char *const ALL[] = {"id", "blobId", "threadId", "mailboxIds", "keywords", "size", "receivedAt", "messageId", "inReplyTo", "references", "from", "to", "cc", "bcc", "replyTo", "subject", "sentAt", "hasAttachment", "preview", "bodyValues", "textBody", "htmlBody", "attachments"};
static void mail_json(Buf *b, const Mail *m, const J *args) {
    static Parts all;
    const J *props = js_get(args, "properties"), *bp = js_get(args, "bodyProperties");
    const Bytes *raw = &m->raw;
    size_t hn = head_end((const char *)raw->p, raw->n);
    const char *h = (const char *)raw->p;
    int n = 0;
    letter_parts(m, &all);
    if (props && props->t != 'a') props = NULL;
    buf_ch(b, '{');
    bool id = false;
    for (int i = 0; i < (props ? props->len : COUNT(ALL)) || !id; i++) {
        const J *p = props ? props->kid : NULL;
        for (int k = 0; p && k < i; k++) p = p->next;
        const char *w = p ? p->s : i < COUNT(ALL) && !props ? ALL[i] : "id";
        id |= str_eq(w, "id");
        if (!S->style && str_eq(w, "preview")) { bool text = false; for (int k = 0; k < all.n; k++) text |= is_text(&all.v[k]); if (!text) continue; } // 0.15 leaves it out
        if (n++) buf_ch(b, ',');
        js_str(b, w), buf_ch(b, ':');
        static const struct { const char *is, *head; int how; } HEADS[] = {{"from", "From", 1}, {"to", "To", 1}, {"cc", "Cc", 1}, {"bcc", "Bcc", 1}, {"replyTo", "Reply-To", 1}, {"messageId", "Message-ID", 2}, {"inReplyTo", "In-Reply-To", 2}, {"references", "References", 2}};
        bool done = false;
        for (int k = 0; k < COUNT(HEADS) && !done; k++) if (str_eq(w, HEADS[k].is)) {
            char *v = trim(folded_out(header_in(h, hn, HEADS[k].head)));
            if (HEADS[k].how == 1) addresses(b, v); else ids(b, v);
            done = true;
        }
        if (done) continue;
        if (str_eq(w, "id")) js_str(b, mail_id(m->id));
        else if (str_eq(w, "blobId")) js_str(b, fmt("r%lld", blob_no(m->id)));
        else if (str_eq(w, "threadId")) js_str(b, fmt("t%lld", m->thread));
        else if (str_eq(w, "mailboxIds")) { int k = 0; buf_ch(b, '{'); for (int x = 0; x < S->boxes.n; x++) if (m->boxes & 1u << x) buf_fmt(b, "%s\"%s\":true", k++ ? "," : "", box_id(x)); buf_ch(b, '}'); }
        else if (str_eq(w, "keywords")) {
            buf_ch(b, '{');
            if (S->style) { bool file = false; for (int x = 0; x < all.n; x++) file |= is_file(&all.v[x]); buf_str(b, file ? "\"$hasattachment\":true" : "\"$hasnoattachment\":true"); }
            for (int x = 0; x < m->n_kw; x++) { if (x || S->style) buf_ch(b, ','); js_str(b, m->kw[x]); buf_str(b, ":true"); }
            buf_ch(b, '}');
        } else if (str_eq(w, "size")) buf_fmt(b, "%zu", raw->n);
        else if (str_eq(w, "receivedAt")) iso(b, m->received);
        else if (str_eq(w, "sentAt")) { struct tm tm = {0}; const char *d = trim(header_in(h, hn, "Date")); if (d && strptime(d, "%a, %d %b %Y %H:%M:%S", &tm)) iso(b, timegm(&tm)); else buf_str(b, "null"); }
        else if (str_eq(w, "subject")) js_str(b, trim(folded_out(header_in(h, hn, "Subject"))));
        else if (str_eq(w, "preview")) preview(b, &all);
        else if (str_eq(w, "hasAttachment")) { bool file = false; for (int x = 0; x < all.n; x++) file |= is_file(&all.v[x]); buf_str(b, file ? "true" : "false"); }
        else if (str_eq(w, "textBody") || str_eq(w, "htmlBody") || str_eq(w, "attachments")) part_list(b, m, &all, bp && bp->t == 'a' ? bp : NULL, w[0] == 't' ? 0 : w[0] == 'h' ? 1 : 2);
        else if (str_eq(w, "bodyValues")) {
            bool every = js_true(args, "fetchAllBodyValues"), text = every || js_true(args, "fetchTextBodyValues"), html = every || js_true(args, "fetchHTMLBodyValues");
            int k = 0;
            buf_ch(b, '{');
            for (int x = 0; x < all.n; x++) {
                const Part *t = &all.v[x];
                if (!is_text(t) || !(str_eq(t->type, "text/html") ? html : text)) continue;
                Buf d = {0};
                decoded(t, &d);
                buf_fmt(b, "%s\"%d\":{\"value\":", k++ ? "," : "", t->no), js_strn(b, d.p ? d.p : "", d.n), buf_str(b, ",\"isEncodingProblem\":false,\"isTruncated\":false}");
                buf_free(&d);
            }
            buf_ch(b, '}');
        } else if (str_eq(w, "headers")) {
            int k = 0;
            buf_ch(b, '[');
            for (const char *l = h, *end = h + hn; l < end;) {
                const char *e = l;
                do { e = memchr(e, '\n', (size_t)(end - e)); e = e ? e + 1 : end; } while (e < end && (*e == ' ' || *e == '\t'));
                const char *c = memchr(l, ':', (size_t)(e - l));
                if (c) { size_t len = (size_t)(e - c) - 1; while (len && (c[len] == '\n' || c[len] == '\r')) len--; buf_str(b, k++ ? ",{\"name\":" : "{\"name\":"), js_strn(b, l, (size_t)(c - l)), buf_str(b, ",\"value\":"), js_strn(b, c + 1, len), buf_ch(b, '}'); }
                l = e;
            }
            buf_ch(b, ']');
        } else if (str_starts(w, "header:")) js_str(b, header_in(h, hn, w + 7));
        else buf_str(b, "null");
    }
    buf_ch(b, '}');
}

// ── Sending ─────────────────────────────────────────────────────
static void hand_on(Sub *s) { // to everybody in the envelope: from here on nobody can call it back
    const Mail *m = &S->mails.v[s->mail - 1];
    s->sent = true;
    for (int i = 0; i < s->n_to; i++) {
        Parted g = {.to = w_dup(s->to[i]), .at = W->now, .sub = s->id, .mail = s->mail};
        bytes_set(&g.raw, m->raw.p, m->raw.n);
        w_push(&S->out, g);
        say("server: a letter leaves for %s, submission %d", g.to, s->id);
        step("leaves", s->id, i);
        person_delivered(&S->out.v[S->out.n - 1]);
    }
}

// ── Methods ─────────────────────────────────────────────────────
typedef struct { Buf *b; bool half, stop; } Call;
static char last_made[24]; // what this request has made last, and how it may be named in the calls that follow
static int made_id; // half: the connection has gone in the middle of it
static void error(Call *c, const char *type);
static void old_new(Buf *b, int t, u64 was) { (void)was; buf_fmt(b, "\"newState\":\"%s\"", state(t)); }
static bool patch_ok(Mail *m, const J *patch, u32 *boxes, const char **bad) { // looked at as a whole before anything is changed
    *boxes = m->boxes;
    for (const J *k = patch->kid; k; k = k->next) {
        if (str_eq(k->key, "mailboxIds")) { *boxes = 0; for (const J *x = k->kid; x; x = x->next) { int i = box_of(x->key); if (i < 0) { *bad = "mailboxIds"; return false; } if (x->t == 'T') *boxes |= 1u << i; } }
        else if (str_starts(k->key, "mailboxIds/")) { int i = box_of(k->key + 11); if (i < 0) { *bad = "mailboxIds"; return false; } if (k->t == 'T') *boxes |= 1u << i; else *boxes &= ~(1u << i); }
        else if (!str_eq(k->key, "keywords") && !str_starts(k->key, "keywords/")) { *bad = k->key; return false; }
    }
    if (!*boxes) { *bad = "mailboxIds"; return false; }
    return true;
}
static bool patch(Mail *m, const J *p, const char **bad) {
    u32 boxes;
    if (!patch_ok(m, p, &boxes, bad)) return false;
    m->boxes = boxes;
    for (const J *k = p->kid; k; k = k->next) {
        if (str_eq(k->key, "keywords")) { while (m->n_kw) keyword(m, m->kw[0], false); for (const J *x = k->kid; x; x = x->next) if (x->t == 'T') keyword(m, x->key, true); }
        else if (str_starts(k->key, "keywords/")) keyword(m, k->key + 9, k->t == 'T');
    }
    change(1u << S_BOX | 1u << S_MAIL);
    m->changed = S->seq;
    return true;
}
static void invalid(Buf *b, const char *what) { W->refused = W->now; buf_str(b, "{\"type\":\"invalidProperties\",\"properties\":["), js_str(b, what), buf_str(b, "]}"); }
static u32 boxes_in(const J *set) { u32 v = 0; for (const J *x = set ? set->kid : NULL; x; x = x->next) { int i = box_of(x->key); if (i < 0) return 0; if (x->t == 'T') v |= 1u << i; } return v; }
static void email_set(Call *c, const J *a) {
    Buf ok = {0}, no = {0}, up = {0}, noup = {0}, del = {0}, nodel = {0};
    int nn[6] = {0};
    const char *was = state(S_MAIL);
    const J *create = js_get(a, "create"), *update = js_get(a, "update"), *destroy = js_get(a, "destroy");
    replaced = destroy;
    for (const J *k = create ? create->kid : NULL; k; k = k->next) {
        Buf raw = {0};
        const char *lost = NULL;
        int no_ = 0;
        u32 boxes = boxes_in(js_get(k, "mailboxIds"));
        letter_write(&raw, k);
        bool good = boxes && js_get(k, "bodyStructure") && body_write(&raw, k, js_get(k, "bodyStructure"), &no_, &lost);
        if (good) {
            Mail *m = mail_add(raw.p, raw.n, boxes, js_get(k, "keywords"), js_s(k, "receivedAt"));
            snprintf(last_made, sizeof last_made, "#%s", k->key), made_id = m->id; // what is sent in the same request names it so (RFC 8620, 5.3)
            if (nn[0]++) buf_ch(&ok, ',');
            js_str(&ok, k->key), buf_fmt(&ok, ":{\"id\":\"%s\",\"threadId\":\"t%d\",\"blobId\":\"r%d\",\"size\":%zu}", mail_id(m->id), m->thread, blob_no(m->id), m->raw.n);
        } else {
            if (nn[1]++) buf_ch(&no, ',');
            js_str(&no, k->key), buf_ch(&no, ':');
            W->refused = W->now;
            if (lost) buf_str(&no, "{\"type\":\"blobNotFound\",\"notFound\":["), js_str(&no, lost), buf_str(&no, "]}");
            else invalid(&no, boxes ? "bodyStructure" : "mailboxIds");
        }
        buf_free(&raw);
    }
    replaced = NULL;
    for (const J *k = update ? update->kid : NULL; k; k = k->next) {
        Mail *m = mail_of(k->key);
        const char *bad = NULL;
        if (m && patch(m, k, &bad)) { if (nn[2]++) buf_ch(&up, ','); js_str(&up, k->key), buf_str(&up, ":null"); continue; }
        if (nn[3]++) buf_ch(&noup, ',');
        js_str(&noup, k->key), buf_ch(&noup, ':');
        if (m) invalid(&noup, bad); else buf_str(&noup, "{\"type\":\"notFound\"}");
    }
    for (const J *k = destroy ? destroy->kid : NULL; k; k = k->next) {
        Mail *m = mail_of(k->s);
        if (m) {
            change(1u << S_BOX | 1u << S_MAIL | 1u << S_THREAD);
            m->gone = true, m->went = S->seq;
            if (W->far) moves_gone(m);
            if (nn[4]++) buf_ch(&del, ',');
            js_str(&del, k->s);
        } else { if (nn[5]++) buf_ch(&nodel, ','); js_str(&nodel, k->s), buf_str(&nodel, ":{\"type\":\"notFound\"}"); }
    }
    buf_fmt(c->b, "[\"Email/set\",{\"accountId\":\"" ACCOUNT "\",\"oldState\":\"%s\",", was), old_new(c->b, S_MAIL, 0);
    if (nn[0]) buf_fmt(c->b, ",\"created\":{%s}", ok.p);
    if (nn[1]) buf_fmt(c->b, ",\"notCreated\":{%s}", no.p);
    if (nn[2]) buf_fmt(c->b, ",\"updated\":{%s}", up.p);
    if (nn[3]) buf_fmt(c->b, ",\"notUpdated\":{%s}", noup.p);
    if (nn[4]) buf_fmt(c->b, ",\"destroyed\":[%s]", del.p);
    if (nn[5]) buf_fmt(c->b, ",\"notDestroyed\":{%s}", nodel.p);
    buf_ch(c->b, '}');
    Buf *all[] = {&ok, &no, &up, &noup, &del, &nodel};
    for (int i = 0; i < 6; i++) buf_free(all[i]);
}
static void full(Buf *no) { S->full_said++, W->bad_server = W->now; buf_str(no, "{\"type\":\"overQuota\"}"); }
static void email_copy(Call *c, const J *a) { // 0.15 finds no letter where one of the two accounts is a shared one
    const char *from = js_s(a, "fromAccountId"), *was = state(S_MAIL);
    Server *const to = S, *const of = !W->far || !W->far->shared ? NULL : str_eq(from, SHARED) ? W->far : str_eq(from, ACCOUNT) ? W->server : NULL;
    Buf ok = {0}, no = {0};
    int n = 0, bad = 0;
    const J *all = js_get(a, "create");
    if (!of || of == to) { error(c, "fromAccountNotFound"); return; }
    for (const J *k = all ? all->kid : NULL; k; k = k->next) {
        at_ = of;
        const Mail *m = S->style ? mail_of(js_s(k, "id")) : NULL;
        const Bytes raw = m ? m->raw : (Bytes){0};
        at_ = to;
        const u32 boxes = boxes_in(js_get(k, "mailboxIds"));
        if (raw.p && boxes && S->full <= W->now) {
            m = mail_add(raw.p, raw.n, boxes, js_get(k, "keywords"), js_s(k, "receivedAt"));
            if (n++) buf_ch(&ok, ',');
            js_str(&ok, k->key), buf_fmt(&ok, ":{\"id\":\"%s\",\"threadId\":\"t%d\",\"blobId\":\"r%d\",\"size\":%zu}", mail_id(m->id), m->thread, blob_no(m->id), m->raw.n);
            continue;
        }
        if (bad++) buf_ch(&no, ',');
        js_str(&no, k->key), buf_ch(&no, ':');
        if (raw.p && boxes) full(&no); else buf_str(&no, "{\"type\":\"notFound\"}");
    }
    buf_fmt(c->b, "[\"Email/copy\",{\"fromAccountId\":\"%s\",\"accountId\":\"%s\",\"oldState\":\"%s\",", from, js_s(a, "accountId"), was), old_new(c->b, S_MAIL, 0);
    if (n) buf_fmt(c->b, ",\"created\":{%s}", ok.p);
    if (bad) buf_fmt(c->b, ",\"notCreated\":{%s}", no.p);
    buf_ch(c->b, '}');
    buf_free(&ok), buf_free(&no);
}
static void email_import(Call *c, const J *a) {
    const char *was = state(S_MAIL);
    Buf ok = {0}, no = {0};
    int n = 0, bad = 0;
    const J *all = js_get(a, "emails");
    for (const J *k = all ? all->kid : NULL; k; k = k->next) {
        Buf made = {0};
        const char *blob = js_s(k, "blobId");
        const Bytes *raw = blob_of(blob, &made);
        u32 boxes = boxes_in(js_get(k, "mailboxIds"));
        if (raw && boxes && S->full > W->now) { if (bad++) buf_ch(&no, ','); js_str(&no, k->key), buf_ch(&no, ':'), full(&no); }
        else if (raw && boxes) {
            Buf longer = {0}; // line_ends: an empty line more after the head, and at the end, unless they are there
            const char *head = S->line_ends ? memmem(raw->p, raw->n, "\r\n\r\n", 4) : NULL;
            if (head && !memmem(raw->p, (size_t)(head - (const char *)raw->p), "multipart/", 10)) head = NULL; // so does James: a letter without parts stays as it is
            if (head) {
                const size_t h = (size_t)(head - (const char *)raw->p) + 4;
                buf_add(&longer, raw->p, h);
                if (raw->n < h + 2 || memcmp((const char *)raw->p + h, "\r\n", 2)) buf_add(&longer, "\r\n", 2);
                buf_add(&longer, (const char *)raw->p + h, raw->n - h);
                if (memcmp(longer.p + longer.n - 4, "\r\n\r\n", 4)) buf_add(&longer, "\r\n", 2);
            }
            Mail *m = mail_add(head ? (const u8 *)longer.p : raw->p, head ? longer.n : raw->n, boxes, js_get(k, "keywords"), js_s(k, "receivedAt"));
            buf_free(&longer);
            if (n++) buf_ch(&ok, ',');
            js_str(&ok, k->key), buf_fmt(&ok, ":{\"id\":\"%s\",\"threadId\":\"t%d\",\"blobId\":\"r%d\",\"size\":%zu}", mail_id(m->id), m->thread, blob_no(m->id), m->raw.n);
        } else { W->refused = W->now; if (bad++) buf_ch(&no, ','); js_str(&no, k->key), buf_ch(&no, ':'); if (raw || !blob || !*blob || blob[1] < '0' || blob[1] > '9') invalid(&no, raw ? "mailboxIds" : "blobId"); else buf_str(&no, "{\"type\":\"blobNotFound\",\"description\":\"BlobId not found.\"}"); }
        buf_free(&made);
    }
    buf_fmt(c->b, "[\"Email/import\",{\"accountId\":\"" ACCOUNT "\",\"oldState\":\"%s\",", was), old_new(c->b, S_MAIL, 0);
    if (n) buf_fmt(c->b, ",\"created\":{%s}", ok.p);
    if (bad) buf_fmt(c->b, ",\"notCreated\":{%s}", no.p);
    buf_ch(c->b, '}');
    buf_free(&ok), buf_free(&no);
}
static void get_begin(Buf *b, const char *method, int t) { buf_fmt(b, "[\"%s\",{\"accountId\":\"" ACCOUNT "\",\"state\":\"%s\",\"list\":[", method, state(t)); }
static void get_end(Buf *b, const Buf *lost) { buf_fmt(b, "],\"notFound\":[%s]}", lost && lost->p ? lost->p : ""); }
static void lost_id(Buf *lost, const char *id) { if (lost->n) buf_ch(lost, ','); js_str(lost, id); }
static void email_get(Call *c, const J *a, const J *want) {
    Buf lost = {0};
    int n = 0;
    get_begin(c->b, "Email/get", S_MAIL);
    for (const J *k = want ? want->kid : NULL; k; k = k->next) {
        const Mail *m = mail_of(k->s);
        if (!m) { lost_id(&lost, k->s); continue; }
        if (n++) buf_ch(c->b, ',');
        mail_json(c->b, m, a);
    }
    get_end(c->b, &lost);
    buf_free(&lost);
}
static void email_query(Call *c, const J *a) {
    const J *f = js_get(a, "filter"), *sort = js_get(a, "sort");
    const char *in = js_s(f, "inMailbox"), *kw = js_s(f, "hasKeyword"), *not = js_s(f, "notKeyword");
    int box = in ? box_of(in) : -1, *v = js_mem((size_t)(S->mails.n + 1) * sizeof *v), n = 0;
    bool up = sort && sort->kid && js_true(sort->kid, "isAscending");
    for (int i = 0; i < S->mails.n; i++) {
        const Mail *m = &S->mails.v[i];
        if ((i64)m->raw.n < (i64)js_n(f, "minSize", 0) || (i64)m->raw.n >= (i64)js_n(f, "maxSize", 1e15)) continue;
        if (m->gone || (in && (box < 0 || !(m->boxes & 1u << box))) || (kw && !mail_has(m, kw)) || (not && mail_has(m, not))) continue;
        int at = n++;
        while (at && S->mails.v[v[at - 1]].received < m->received) v[at] = v[at - 1], at--; // the newest first; of the same second the older one
        v[at] = i;
    }
    if (up) for (int i = 0; i < n / 2; i++) { int x = v[i]; v[i] = v[n - 1 - i]; v[n - 1 - i] = x; }
    int from = (int)js_n(a, "position", 0), limit = (int)js_n(a, "limit", 5000);
    buf_fmt(c->b, "[\"Email/query\",{\"accountId\":\"" ACCOUNT "\",\"queryState\":\"%s\",\"canCalculateChanges\":true,\"position\":%d,\"ids\":[", state(S_MAIL), from);
    for (int i = from, k = 0; i < n && k < limit; i++, k++) buf_fmt(c->b, "%s\"%s\"", k ? "," : "", mail_id(S->mails.v[v[i]].id));
    buf_ch(c->b, ']');
    if (js_true(a, "calculateTotal")) buf_fmt(c->b, ",\"total\":%d", n);
    buf_ch(c->b, '}');
}
static void error(Call *c, const char *type) { W->bad_server = W->now; buf_fmt(c->b, "[\"error\",{\"type\":\"%s\"}", type); }
static bool since(const J *a, int t, u64 *from) { const char *s = js_s(a, "sinceState"); *from = s && *s == 's' ? strtoull(s + 1, NULL, 10) : 0; return s && (str_eq(s, "n") || *s == 's') && *from <= S->at[t]; }
static void changes(Call *c, const J *a, bool threads) {
    const int t = threads ? S_THREAD : S_MAIL;
    u64 from;
    Buf v[3] = {0};
    if (!since(a, t, &from)) { error(c, "cannotCalculateChanges"); return; }
    for (int i = 0; i < S->mails.n; i++) {
        const Mail *m = &S->mails.v[i];
        if (threads) { bool first = true; for (int k = 0; k < i; k++) first &= S->mails.v[k].thread != m->thread; if (!first) continue; }
        int which = m->gone ? m->went > from && m->made <= from ? 2 : -1 : m->made > from ? 0 : !threads && m->changed > from ? 1 : -1;
        if (which >= 0) buf_fmt(&v[which], "%s\"%s\"", v[which].n ? "," : "", threads ? fmt("t%lld", m->thread) : mail_id(m->id));
    }
    buf_fmt(c->b, "[\"%s/changes\",{\"accountId\":\"" ACCOUNT "\",\"oldState\":\"%s\",\"newState\":\"%s\",\"hasMoreChanges\":false,\"created\":[%s],\"updated\":[%s],\"destroyed\":[%s]}", threads ? "Thread" : "Email", js_s(a, "sinceState"),
            state(t), v[0].p ? v[0].p : "", v[1].p ? v[1].p : "", v[2].p ? v[2].p : "");
    for (int i = 0; i < 3; i++) buf_free(&v[i]);
}
static void thread_get(Call *c, const J *want) {
    Buf lost = {0};
    int n = 0;
    get_begin(c->b, "Thread/get", S_THREAD);
    for (const J *k = want ? want->kid : NULL; k; k = k->next) {
        int t = number(k->s, 't'), of = 0;
        for (int i = 0; i < S->mails.n; i++) of += !S->mails.v[i].gone && S->mails.v[i].thread == t;
        if (!of) { lost_id(&lost, k->s); continue; }
        buf_fmt(c->b, "%s{\"id\":\"t%d\",\"emailIds\":[", n++ ? "," : "", t);
        for (int i = 0, x = 0; i < S->mails.n; i++) if (!S->mails.v[i].gone && S->mails.v[i].thread == t) buf_fmt(c->b, "%s\"%s\"", x++ ? "," : "", mail_id(S->mails.v[i].id));
        buf_str(c->b, "]}");
    }
    get_end(c->b, &lost);
    buf_free(&lost);
}
static bool asked(const J *props, const char *name) { // is this property wanted?
    if (!props || props->t != 'a' || str_eq(name, "id")) return true;
    for (const J *p = props->kid; p; p = p->next) if (str_eq(p->s, name)) return true;
    return false;
}
static void object(Buf *b, const char *json, const J *props) { // of it, what is wanted
    int n = 0;
    const J *o = js_read(json, strlen(json));
    buf_ch(b, '{');
    for (const J *k = o ? o->kid : NULL; k; k = k->next) if (asked(props, k->key)) { if (n++) buf_ch(b, ','); js_str(b, k->key), buf_ch(b, ':'), js_put(b, k); }
    buf_ch(b, '}');
}
static void mailbox_get(Call *c, const J *a, const J *want) {
    Buf lost = {0};
    int n = 0;
    get_begin(c->b, "Mailbox/get", S_BOX);
    for (int i = 0; i < S->boxes.n; i++) {
        bool in = !want || want->t != 'a';
        for (const J *k = want && want->t == 'a' ? want->kid : NULL; k; k = k->next) in |= str_eq(k->s, box_id(i));
        if (!in) continue;
        int all = 0, unread = 0;
        for (int k = 0; k < S->mails.n; k++) { const Mail *m = &S->mails.v[k]; if (!m->gone && m->boxes & 1u << i) all++, unread += !mail_has(m, "$seen"); }
        Buf o = {0};
        buf_str(&o, "{\"id\":"), js_str(&o, box_id(i)), buf_str(&o, ",\"name\":"), js_str(&o, S->boxes.v[i].name), buf_str(&o, ",\"parentId\":null,\"role\":"), js_str(&o, S->boxes.v[i].role);
        buf_fmt(&o, ",\"sortOrder\":0,\"isSubscribed\":true,\"totalEmails\":%d,\"unreadEmails\":%d,\"totalThreads\":%d,\"unreadThreads\":%d,\"myRights\":{\"mayReadItems\":true,\"mayAddItems\":true,\"mayRemoveItems\":true,\"maySetSeen\":true,"
                "\"maySetKeywords\":true,\"mayCreateChild\":true,\"mayRename\":true,\"maySubmit\":true,\"mayDelete\":true,\"mayShare\":true}}", all, unread, all, unread);
        if (n++) buf_ch(c->b, ',');
        object(c->b, o.p, js_get(a, "properties"));
        buf_free(&o);
    }
    for (const J *k = want && want->t == 'a' ? want->kid : NULL; k; k = k->next) if (box_of(k->s) < 0) lost_id(&lost, k->s);
    get_end(c->b, &lost);
    buf_free(&lost);
}
static void mailbox_set(Call *c, const J *a) {
    const char *was = state(S_BOX);
    const J *create = js_get(a, "create");
    Buf ok = {0};
    for (const J *k = create ? create->kid : NULL; k && S->boxes.n < 26; k = k->next) {
        w_push(&S->boxes, ((Mbox){w_dup(js_s(k, "name") ? js_s(k, "name") : "?"), w_dup(js_s(k, "role"))}));
        change(1u << S_BOX);
        if (ok.n) buf_ch(&ok, ',');
        js_str(&ok, k->key), buf_fmt(&ok, ":{\"id\":\"%s\"}", box_id(S->boxes.n - 1));
    }
    buf_fmt(c->b, "[\"Mailbox/set\",{\"accountId\":\"" ACCOUNT "\",\"oldState\":\"%s\",\"newState\":\"%s\",\"created\":{%s}}", was, state(S_BOX), ok.p ? ok.p : "");
    buf_free(&ok);
}
static const char *undo_status(const Sub *s) { return s->canceled ? "canceled" : s->sent ? "final" : "pending"; }
static void sub_get(Call *c, const J *a, const J *want) {
    Buf lost = {0};
    int n = 0;
    const J *props = js_get(a, "properties");
    get_begin(c->b, "EmailSubmission/get", S_SUB);
    const bool every = S->style && (!want || want->t == '0'); // without ids 1.3 gives all, 0.15 none
    const J *k = want ? want->kid : NULL;
    for (int at = 0; every ? at < S->subs.n : k != NULL; at++, k = every ? NULL : k->next) {
        if (every && S->subs.v[at].gone) continue;
        const Sub *s = every ? &S->subs.v[at] : sub_of(k->s);
        if (!s) { lost_id(&lost, k->s); continue; }
        static const char *const all[] = {"id", "emailId", "identityId", "threadId", "sendAt", "undoStatus", "deliveryStatus"};
        buf_str(c->b, n++ ? ",{" : "{");
        int x = 0;
        for (int i = 0; i < COUNT(all); i++) {
            bool in = !props || props->t != 'a' || !i;
            for (const J *p = props ? props->kid : NULL; p; p = p->next) in |= str_eq(p->s, all[i]);
            if (!in) continue;
            if (x++) buf_ch(c->b, ',');
            js_str(c->b, all[i]), buf_ch(c->b, ':');
            if (i == 0) js_str(c->b, fmt("q%d", s->id)); else if (i == 1) js_str(c->b, mail_id(s->mail)); else if (i == 2) js_str(c->b, "b"); else if (i == 3) js_str(c->b, fmt("t%lld", S->mails.v[s->mail - 1].thread));
            else if (i == 4) iso(c->b, s->send_at); else if (i == 5) js_str(c->b, undo_status(s));
            else {
                buf_ch(c->b, '{');
                for (int t = 0; t < s->n_to; t++) {
                    if (t) buf_ch(c->b, ',');
                    js_str(c->b, s->to[t]);
                    if (s->refused) buf_str(c->b, ":{\"delivered\":\"no\",\"smtpReply\":"), js_str(c->b, s->refused), buf_str(c->b, ",\"displayed\":\"unknown\"}");
                    else buf_str(c->b, S->style ? ":{\"delivered\":\"yes\",\"smtpReply\":\"250 2.1.5 OK\",\"displayed\":\"unknown\"}" : ":{\"delivered\":\"unknown\",\"smtpReply\":\"250 2.1.5 Queued\",\"displayed\":\"unknown\"}");
                }
                buf_ch(c->b, '}');
            }
        }
        buf_ch(c->b, '}');
    }
    get_end(c->b, &lost);
    buf_free(&lost);
}
static void sub_query(Call *c, const J *a) {
    const J *f = js_get(a, "filter"), *mails = js_get(f, "emailIds");
    const char *st = js_s(f, "undoStatus");
    int k = 0, from = (int)js_n(a, "position", 0), limit = (int)js_n(a, "limit", 5000);
    buf_fmt(c->b, "[\"EmailSubmission/query\",{\"accountId\":\"" ACCOUNT "\",\"queryState\":\"%s\",\"canCalculateChanges\":true,\"position\":%d,\"ids\":[", state(S_SUB), from);
    for (int i = 0; i < S->subs.n && k < limit; i++) {
        const Sub *s = &S->subs.v[i];
        bool in = !mails;
        for (const J *m = mails ? mails->kid : NULL; m; m = m->next) in |= str_eq(m->s, mail_id(s->mail));
        if (!S->style && str_eq(st, "pending")) in = false; // 0.15 finds none, also when one waits
        const bool is = !st || str_eq(st, undo_status(s)) || (!S->style && str_eq(st, "final") && !s->canceled); // 0.15 counts those that wait among the final ones
        if (!s->gone && in && is && from-- <= 0) buf_fmt(c->b, "%s\"q%d\"", k++ ? "," : "", s->id);
    }
    buf_str(c->b, "]}");
}
static void sub_set(Call *c, const J *a) {
    const char *was = state(S_SUB);
    const J *create = js_get(a, "create"), *update = js_get(a, "update"), *destroy = js_get(a, "destroy"), *after = js_get(a, "onSuccessUpdateEmail");
    Buf ok = {0}, no = {0}, up = {0}, noup = {0}, del = {0}, nodel = {0}, second = {0};
    int n2 = 0;
    const char *mail_was = NULL;
    for (const J *k = create ? create->kid : NULL; k && !c->stop; k = k->next) {
        const char *email = js_s(k, "emailId");
        const J *env = js_get(k, "envelope"), *to = js_get(env, "rcptTo");
        Mail *m = mail_of(email && *email == '#' ? made_id && str_eq(email, last_made) ? mail_id(made_id) : "" : email);
        if (!m || !js_s(k, "identityId")) { if (no.n) buf_ch(&no, ','); js_str(&no, k->key), buf_ch(&no, ':'), invalid(&no, !m ? "emailId" : "identityId"); continue; }
        email = w_dup(mail_id(m->id));
        const char *hold = js_s(js_get(js_get(env, "mailFrom"), "parameters"), "HOLDFOR");
        Sub s = {.id = S->subs.n + 1, .mail = m->id, .from = w_dup(js_s(js_get(env, "mailFrom"), "email")), .at = W->now, .send_at = wall() + (hold ? atoll(hold) : 0)};
        Buf heads = {0}; // without an envelope, or with nobody in it: whoever the letter names
        static const char *const names[] = {"To", "Cc", "Bcc"};
        for (int h = 0; h < 3 && (!to || !to->len); h++) { char *v = mail_header(&m->raw, names[h]); if (v) buf_fmt(&heads, "%s%s", heads.n ? "," : "", v); free(v); }
        if (heads.n) { Buf list = {0}; addresses(&list, heads.p); to = js_read(list.p, list.n); buf_free(&list); }
        buf_free(&heads);
        for (const J *t = to ? to->kid : NULL; t; t = t->next) { s.to = w_grow(s.to, (size_t)(s.n_to + 1) * sizeof *s.to); s.to[s.n_to++] = w_dup(js_s(t, "email")); }
        if (!hold && c->half) { // Stalwart 0.15 hands the letter on first and writes it down afterwards
            hand_on(&s);
            c->stop = true;
            say("server: the connection went before the submission was written down: nothing here knows of it");
            break;
        }
        change(1u << S_SUB);
        w_push(&S->subs, s);
        Sub *in = &S->subs.v[S->subs.n - 1];
        if (hold) due_add(W->now + atoll(hold) * SECOND, EV_WORK, 0, (size_t)in->id, NULL); else hand_on(in);
        if (ok.n) buf_ch(&ok, ',');
        js_str(&ok, k->key), buf_fmt(&ok, ":{\"id\":\"q%d\"", in->id);
        if (S->style) buf_str(&ok, ",\"sendAt\":"), iso(&ok, in->send_at), buf_str(&ok, ",\"undoStatus\":\"pending\"");
        buf_ch(&ok, '}');
        for (const J *u = after ? after->kid : NULL; u; u = u->next) if (*u->key == '#' && str_eq(u->key + 1, k->key)) {
            const char *bad = NULL;
            if (!mail_was) mail_was = state(S_MAIL);
            m = mail_of(email);
            if (m && patch(m, u, &bad)) { if (n2++) buf_ch(&second, ','); js_str(&second, email), buf_str(&second, ":null"); }
        }
    }
    for (const J *k = update ? update->kid : NULL; k; k = k->next) {
        Sub *s = sub_of(k->key);
        if (s && !s->sent && !s->canceled && str_eq(js_s(k, "undoStatus"), "canceled")) { change(1u << S_SUB); s->canceled = true; if (up.n) buf_ch(&up, ','); js_str(&up, k->key), buf_str(&up, ":null"); }
        else { if (noup.n) buf_ch(&noup, ','); js_str(&noup, k->key), buf_str(&noup, s ? ":{\"type\":\"cannotUnsend\",\"description\":\"The requested message is no longer in the queue.\"}" : ":{\"type\":\"notFound\"}"); }
    }
    for (const J *k = destroy ? destroy->kid : NULL; k; k = k->next) {
        Sub *s = sub_of(k->s);
        if (s) { change(1u << S_SUB); s->gone = true; if (del.n) buf_ch(&del, ','); js_str(&del, k->s); }
        else { if (nodel.n) buf_ch(&nodel, ','); js_str(&nodel, k->s), buf_str(&nodel, ":{\"type\":\"notFound\"}"); }
    }
    buf_str(c->b, "[\"EmailSubmission/set\",{\"accountId\":\"" ACCOUNT "\",");
    if (S->style) buf_fmt(c->b, "\"oldState\":\"%s\",", was);
    old_new(c->b, S_SUB, 0);
    struct { const char *name; Buf *b; char o, z; } outs[] = {{"created", &ok, '{', '}'}, {"notCreated", &no, '{', '}'}, {"updated", &up, '{', '}'}, {"notUpdated", &noup, '{', '}'}, {"destroyed", &del, '[', ']'}, {"notDestroyed", &nodel, '{', '}'}};
    for (int i = 0; i < COUNT(outs); i++) { if (outs[i].b->n) buf_fmt(c->b, ",\"%s\":%c%s%c", outs[i].name, outs[i].o, outs[i].b->p, outs[i].z); buf_free(outs[i].b); }
    buf_ch(c->b, '}');
    if (n2) { // the second answer has the number of the same call
        buf_str(c->b, "\1");
        buf_fmt(c->b, "[\"Email/set\",{\"accountId\":\"" ACCOUNT "\",\"oldState\":\"%s\",\"newState\":\"%s\",\"updated\":{%s}}", mail_was, state(S_MAIL), second.p);
    }
    buf_free(&second);
}
static void identity_get(Call *c, const J *a) {
    get_begin(c->b, "Identity/get", S_BOX);
    object(c->b, "{\"id\":\"b\",\"name\":\"Ana Test\",\"email\":\"ana@example.org\",\"replyTo\":null,\"bcc\":null,\"textSignature\":\"\",\"htmlSignature\":\"\",\"mayDelete\":true}", js_get(a, "properties"));
    get_end(c->b, NULL);
}

#include "things.h"
static const J *resolved(const J *a, const J *done, const J **ids_) { // "#ids": out of an answer before this one. false: there is none
    const J *r = js_get(a, "#ids"), *plain = js_get(a, "ids");
    *ids_ = plain;
    if (!r) return a;
    const char *of = js_s(r, "resultOf"), *name = js_s(r, "name"), *path = js_s(r, "path");
    for (const J *x = done; x; x = x->next) {
        const J *m = x->kid, *v = m ? m->next : NULL, *id = v ? v->next : NULL;
        if (!id || !str_eq(id->s, of) || !str_eq(m->s, name) || !path) continue;
        *ids_ = js_get(v, path + 1);
        return *ids_ ? a : NULL;
    }
    return NULL;
}
static bool one_fails; // of the request that is done now one method answers with an error, and is not done
static void api(Buf *out, const J *req, bool half) {
    const J *calls = js_get(req, "methodCalls");
    J *done = NULL, **tail = &done;
    int n = 0, at = 0, half_at = half ? dice(R_SERVER, MAX(calls ? calls->len : 1, 1)) : -1, fails = one_fails ? dice(R_SERVER, MAX(calls ? calls->len : 1, 1)) : -1;
    made_id = 0;
    buf_str(out, "{\"methodResponses\":[");
    for (const J *c = calls ? calls->kid : NULL; c; c = c->next, at++) {
        const J *name = c->kid, *a = name ? name->next : NULL, *id = a ? a->next : NULL, *want;
        Buf b = {0};
        Call k = {&b, at == half_at, false};
        if (!id || name->t != 's') continue;
        const char *m = name->s;
        if (k.half && !str_eq(m, "EmailSubmission/set")) { say("server: the connection went, %s and what follows is not done", m); break; }
        const J *wants = js_get(a, "properties");
        if (str_eq(m, "Email/get") && wants && wants->len == 3 && wants->kid->next && str_eq(wants->kid->next->s, "messageId") && !S->alone) S->looked = W->now; // find_letter. Also when it gets no answer to that: then it does not know. Not a question that is done late, when the program has long asked again
        const bool wont = S->stubborn > 0 && !W->quiet_faults && str_eq(m, "Email/set") && js_get(a, "destroy") && chance(R_SERVER, S->stubborn);
        Server *const whose = at_;
        if (W->far && W->far->shared && str_eq(js_s(a, "accountId"), SHARED)) at_ = W->far;
        S->refusals += wont;
        if (at == fails || wont || (W->all_busy && W->now >= W->busy_from && W->now < W->busy_to && !W->quiet_faults)) error(&k, "serverUnavailable"), S->kept_one |= str_eq(m, "Email/set");
        else if (!resolved(a, done, &want)) error(&k, "invalidResultReference");
        else if (!str_eq(js_s(a, "accountId"), ACCOUNT) && !(W->far && W->far->shared && str_eq(js_s(a, "accountId"), SHARED))) error(&k, "accountNotFound");
        else if (str_eq(m, "Email/get")) email_get(&k, a, want);
        else if (str_eq(m, "Email/set") && js_s(a, "ifInState") && !str_eq(js_s(a, "ifInState"), state(S_MAIL))) buf_str(&b, "[\"error\",{\"type\":\"stateMismatch\"}"); // as both Stalwarts do: a request that is done late does not delete what has changed since
        else if (str_eq(m, "Email/set")) email_set(&k, a);
        else if (str_eq(m, "Email/import")) email_import(&k, a);
        else if (str_eq(m, "Email/copy")) email_copy(&k, a);
        else if (str_eq(m, "Email/query")) email_query(&k, a);
        else if (str_eq(m, "Email/changes")) changes(&k, a, false);
        else if (str_eq(m, "Thread/changes")) changes(&k, a, true);
        else if (str_eq(m, "Thread/get")) thread_get(&k, want);
        else if (str_eq(m, "Mailbox/get")) mailbox_get(&k, a, want);
        else if (str_eq(m, "Mailbox/set")) mailbox_set(&k, a);
        else if (str_eq(m, "Identity/get")) identity_get(&k, a);
        else if (str_eq(m, "EmailSubmission/get")) sub_get(&k, a, want);
        else if (str_eq(m, "EmailSubmission/query")) sub_query(&k, a);
        else if (str_eq(m, "EmailSubmission/set")) sub_set(&k, a);
        else if (things_call(&k, m, a, want)) { things_other(true); if (strstr(m, "/set")) { Buf x_ = {0}; js_put(&x_, a); say("server%s: is asked for %s %.900s", S == W->far ? " far" : " ana", m, x_.p); buf_free(&x_); } }
        else error(&k, "unknownMethod");
        for (char *p = b.p; at_ != whose && p && (p = strstr(p, "{\"accountId\":\"" ACCOUNT "\""));) p += strlen("{\"accountId\":\""), *p = *SHARED; // it answers for the account that was asked
        at_ = whose;
        if (str_eq(m, "Email/set") || str_eq(m, "Email/import") || str_eq(m, "Email/copy")) { Buf x_ = {0}; js_put(&x_, a); say("server: is asked for %s %.400s", m, x_.p); buf_free(&x_); } // only what it does: what it refuses for a state that is over is not done
        say("server%s: %s %s -> %.300s", S->keeps ? S == W->far ? " far" : " ana" : "", m, id->s, b.p ? b.p : "");
        if (k.stop) { buf_free(&b); break; }
        for (char *p = b.p, *next; p; p = next) {
            next = strchr(p, '\1');
            if (next) *next++ = 0;
            if (n++) buf_ch(out, ',');
            size_t from = out->n;
            buf_str(out, p), buf_ch(out, ','), js_str(out, id->s), buf_ch(out, ']');
            J *r = js_read(out->p + from, out->n - from);
            if (!r) sim_bug("the server has written something that is no JSON: %.400s", out->p + from);
            *tail = r, tail = &r->next;
        }
        buf_free(&b);
    }
    buf_str(out, "],\"sessionState\":\"c27646f4\"}");
}
static const char SESSION[] = "{\"capabilities\":{\"urn:ietf:params:jmap:core\":{\"maxSizeUpload\":50000000,\"maxConcurrentUpload\":4,\"maxSizeRequest\":10000000,\"maxConcurrentRequests\":4,\"maxCallsInRequest\":16,\"maxObjectsInGet\":500,\"maxObjectsInSet\":500,"
    "\"collationAlgorithms\":[\"i;ascii-numeric\",\"i;ascii-casemap\",\"i;unicode-casemap\"]},\"urn:ietf:params:jmap:mail\":{},\"urn:ietf:params:jmap:submission\":{}},\"accounts\":{\"" ACCOUNT "\":{\"name\":\"ana@example.org\",\"isPersonal\":true,\"isReadOnly\":false,"
    "\"accountCapabilities\":{\"urn:ietf:params:jmap:mail\":{\"maxMailboxesPerEmail\":100,\"maxMailboxDepth\":10,\"maxSizeMailboxName\":255,\"maxSizeAttachmentsPerEmail\":50000000,\"emailQuerySortOptions\":[\"receivedAt\"],\"mayCreateTopLevelMailbox\":true},"
    "\"urn:ietf:params:jmap:submission\":{\"maxDelayedSend\":2592000,\"submissionExtensions\":{\"FUTURERELEASE\":[]}}}}},\"primaryAccounts\":{\"urn:ietf:params:jmap:mail\":\"" ACCOUNT "\",\"urn:ietf:params:jmap:submission\":\"" ACCOUNT "\"},"
    "\"username\":\"ana\",\"apiUrl\":\"/jmap/\",\"downloadUrl\":\"/jmap/download/{accountId}/{blobId}/{name}?accept={type}\",\"uploadUrl\":\"/jmap/upload/{accountId}/\",\"eventSourceUrl\":\"/jmap/eventsource/?types={types}&closeafter={closeafter}&ping={ping}\",\"state\":\"c27646f4\"}";

// ── HTTP ────────────────────────────────────────────────────────
static void answer(Wire *w, int status, const char *type, const void *body, size_t n) {
    Buf b = {0};
    char later[60];
    snprintf(later, sizeof later, "%s%s", status == 503 || status == 429 ? "retry-after: 3\r\n" : "", W->all_closes && !W->quiet_faults ? "connection: close\r\n" : "");
    if (S->chunks) {
        buf_fmt(&b, "HTTP/1.1 %d %s\r\ncontent-type: %s\r\ntransfer-encoding: chunked\r\n%s\r\n", status, status == 200 ? "OK" : "Trouble", type, later);
        for (size_t at = 0, k; at < n; at += k) k = 1 + (size_t)dice(R_SERVER, 3000), k = MIN(k, n - at), buf_fmt(&b, "%zx\r\n", k), buf_add(&b, (const char *)body + at, k), buf_str(&b, "\r\n");
        buf_str(&b, "0\r\n\r\n");
    } else {
        buf_fmt(&b, "HTTP/1.1 %d %s\r\ncontent-type: %s\r\ncontent-length: %zu\r\n%s\r\n", status, status == 200 ? "OK" : "Trouble", type, n, later);
        buf_add(&b, body, n);
    }
    wire_answer(w, b.p, b.n, false);
    buf_free(&b);
}
static void trouble(Wire *w, int status, const char *detail) {
    Buf b = {0};
    buf_fmt(&b, "{\"type\":\"about:blank\",\"status\":%d,\"title\":\"Trouble\",\"detail\":\"%s\"}", status, detail);
    say("server: %d %s", status, detail);
    W->bad_server = W->now;
    answer(w, status, "application/problem+json", b.p, b.n);
    buf_free(&b);
}
static void session(Wire *w, bool dato) {
    Buf b = {0};
    const char *s = SESSION;
    for (const char *t; dato && (t = strstr(s, "ana")); s = t + 3) buf_add(&b, s, (size_t)(t - s)), buf_str(&b, "dato");
    if (W->far && W->far->shared) {
        const char *at = strstr(s, "\"accounts\":{") + 12;
        buf_add(&b, s, (size_t)(at - s));
        buf_str(&b, "\"" SHARED "\":{\"name\":\"team@example.org\",\"isPersonal\":false,\"isReadOnly\":false,\"accountCapabilities\":{\"urn:ietf:params:jmap:mail\":{\"maxMailboxesPerEmail\":100,\"maxMailboxDepth\":10,\"maxSizeMailboxName\":255,\"maxSizeAttachmentsPerEmail\":50000000,\"emailQuerySortOptions\":[\"receivedAt\"],\"mayCreateTopLevelMailbox\":true}}},");
        s = at;
    }
    buf_str(&b, s);
    if (S->keeps) { // behind the word for each of the three places in which the session says what it can do
        static const struct { const char *behind, *more; } IN[] = {{"\"urn:ietf:params:jmap:submission\":{}", ",\"urn:ietf:params:jmap:contacts\":{},\"urn:ietf:params:jmap:calendars\":{}"},
            {"\"accountCapabilities\":{", "\"urn:ietf:params:jmap:contacts\":{\"maxAddressBooksPerCard\":1,\"mayCreateAddressBook\":true},\"urn:ietf:params:jmap:calendars\":{\"maxCalendarsPerEvent\":1,\"mayCreateCalendar\":true},"},
            {"\"primaryAccounts\":{", "\"urn:ietf:params:jmap:contacts\":\"" ACCOUNT "\",\"urn:ietf:params:jmap:calendars\":\"" ACCOUNT "\","}};
        Buf all = {0};
        s = b.p;
        for (int i = 0; i < 3; i++) { const char *at = strstr(s, IN[i].behind) + strlen(IN[i].behind); buf_add(&all, s, (size_t)(at - s)), buf_str(&all, IN[i].more), s = at; }
        buf_str(&all, s), buf_free(&b), b = all;
    }
    answer(w, 200, "application/json", b.p, b.n);
    buf_free(&b);
}
static void serve(Wire *w, const char *req, size_t n, bool half) { // one whole request
    size_t h = head_end(req, n);
    char method[8] = "", path[600] = "";
    sscanf(req, "%7s %599s", method, path);
    const char *body = req + h, *auth;
    n -= h;
    js_reset();
    auth = trim(header_in(req, h, "Authorization"));
    say("server: %s %s, %zu bytes", method, path, n);
    step("serves", w ? w->id : 0, (i64)n);
    Wire none = {.told = true};
    if (!w) w = &none;
    const bool dato = W->far && !W->far->shared && str_eq(auth, "Basic ZGF0bzpkYXRvLXNlY3JldA==");
    at_ = dato ? W->far : W->server;
    if (!dato && !str_eq(auth, "Basic YW5hOmFuYS1zZWNyZXQ=")) { trouble(w, 401, "You have to authenticate first."); return; }
    if (str_starts(path, "/jmap/session") || str_starts(path, "/.well-known/jmap")) session(w, dato);
    else if (str_starts(path, "/jmap/upload/" SHARED) && S->style) trouble(w, 403, "Files can only be uploaded to your own account. Upload to your account and use the returned blobId in the shared account.");
    else if (str_starts(path, "/jmap/upload/")) {
        Blob u = {.id = S->blobs.n + 1, .at = W->now};
        bytes_set(&u.data, body, n);
        w_push(&S->blobs, u);
        Buf b = {0};
        buf_fmt(&b, "{\"accountId\":\"" ACCOUNT "\",\"blobId\":\"u%d\",\"type\":\"application/octet-stream\",\"size\":%zu}", u.id + (str_starts(path, "/jmap/upload/" SHARED) ? FAR : 0), n);
        answer(w, 200, "application/json", b.p, b.n);
        buf_free(&b);
    } else if (str_starts(path, "/jmap/download/")) {
        char id[60] = "";
        Buf made = {0};
        sscanf(path, "/jmap/download/%*[^/]/%59[^/]", id);
        const Bytes *data = blob_of(id, &made);
        if (data) answer(w, 200, "application/octet-stream", data->p, data->n); else trouble(w, 404, "The requested resource does not exist on this server.");
        buf_free(&made);
    } else if (str_starts(path, "/jmap/eventsource/")) {
        static const char head[] = "HTTP/1.1 200 OK\r\ncontent-type: text/event-stream; charset=utf-8\r\ncache-control: no-store\r\ntransfer-encoding: chunked\r\n\r\n";
        w->stream = true, w->far = dato;
        wire_answer(w, head, sizeof head - 1, false);
        due_add(W->now + 30 * SECOND, EV_PUSH, w->id, 1, NULL);
    } else if (str_starts(path, "/jmap/")) {
        const J *j = js_read(body, n);
        if (!j || !js_get(j, "methodCalls")) { trouble(w, 400, "The request did not parse as I-JSON."); return; }
        Buf b = {0};
        api(&b, j, half);
        answer(w, 200, "application/json; charset=utf-8", b.p, b.n);
        buf_free(&b);
    } else trouble(w, 404, "The requested resource does not exist on this server.");
}
void server_bytes(Wire *w) { // is a request complete?
    if (w->stream || !w->up.n) return;
    const char *p = (const char *)w->up.p;
    size_t h = head_end(p, w->up.n);
    if (h == w->up.n && !(h > 4 && !memcmp(p + h - 4, "\r\n\r\n", 4))) return;
    js_reset();
    char *len = trim(header_in(p, h, "Content-Length"));
    size_t n = h + (len ? strtoull(len, NULL, 10) : 0);
    if (w->up.n < n) return;
    char *req = w_alloc(n + 1);
    memcpy(req, p, n);
    memmove(w->up.p, w->up.p + n, w->up.n -= n);
    double ms = chance(R_SERVER, .03) ? between(R_SERVER, 100, 5000) : between(R_SERVER, .3, 20);
    if (!memcmp(req, "POST /jmap/upload/", 18)) ms += (double)n / 1000 * W->mood.up; // a slow line up
    if (w->fault == F_REQ_LATE) { // the program hears at once that the connection is gone, and the server does it all the same
        ms = 50 + w->fault_arg % 20000;
        due_add(W->now + 1000, EV_BREAKS, w->id, 0, NULL);
    }
    due_add(W->now + (i64)(ms * 1e6), EV_WORK, w->id, n, req);
}
void server_gone(Wire *w) { bytes_free(&w->up); }
void server_ev(const Ev *e) {
    Wire *w = wire_of(e->wire);
    at_ = w && w->far ? W->far : W->server;
    if (e->kind == EV_WORK && !e->data) { // a letter that was held until now
        Sub *s = &S->subs.v[e->n - 1];
        if (!s->canceled && !s->gone) { js_reset(); change(1u << S_SUB); hand_on(s); }
    } else if (e->kind == EV_WORK) {
        const Fault f = w ? w->fault : F_NONE;
        const int arg = w ? w->fault_arg : 0;
        if (f == F_REQ_BUSY && arg % 5 < 3) { trouble(w, arg % 5 == 0 ? 503 : arg % 5 == 1 ? 429 : 500, "Try again later."); w_free(e->data); return; }
        if (f == F_REQ_SILENT && arg % 2) { say("server: it never came to this request"); w_free(e->data); return; }
        bool left = w && (w->told || w->program_gone) && f != F_REQ_LATE; // whoever asked has gone meanwhile: done, not done, or half of it
        int how = left ? dice(R_SERVER, 3) : 0;
        S->alone = left || f == F_REQ_LATE;
        if (how == 1) say("server: whoever asked has gone, it is not done");
        else {
            one_fails = (f == F_REQ_BUSY && arg % 5 == 4) || (S->cranky > 0 && !W->quiet_faults && W->armed_at >= 0 && chance(R_SERVER, S->cranky));
            if (f == F_REQ_BUSY && arg % 5 == 3) { Wire keep = *w; w->told = true; serve(w, e->data, e->n, false); w->told = keep.told; trouble(w, 502, "Something behind the proxy did not answer."); } // done, and an answer that does not say so
            else serve(w, e->data, e->n, how == 2 || f == F_REQ_HALF);
            one_fails = false;
            if (f == F_REQ_HALF && w) due_add(W->now, EV_BREAKS, w->id, 1, NULL);
        }
        w_free(e->data);
        if (w && w->up.n) server_bytes(w);
    } else if (e->kind == EV_PUSH && w && !w->told && w->stream) {
        Buf b = {0}, out = {0};
        static const char *const types[] = {"Mailbox", "Email", "Thread", "EmailSubmission", "Calendar", "CalendarEvent", "AddressBook", "ContactCard"};
        js_reset();
        if (e->n) { buf_str(&b, "event: ping\ndata: {\"interval\": 30000}\n\n"); due_add(W->now + 30 * SECOND, EV_PUSH, w->id, 1, NULL); }
        else {
            int n = 0;
            buf_str(&b, "event: state\ndata: {\"@type\":\"StateChange\",\"changed\":{\"" ACCOUNT "\":{");
            for (int i = 0; i < COUNT(types); i++) if (w->owed & 1u << i) buf_fmt(&b, "%s\"%s\":\"%s\"", n++ ? "," : "", types[i], state(i));
            buf_str(&b, "}}}\n\n");
            w->owed = 0, w->pushing = false;
        }
        buf_fmt(&out, "%zX\r\n%s\r\n", b.n, b.p);
        wire_answer(w, out.p, out.n, false);
        buf_free(&b), buf_free(&out);
    }
}
