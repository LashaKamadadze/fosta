// Messages, put together: RFC 5322, 2045 to 2049, 2231, 3676.
#include "pim/civil.h"
#include "pim/mime_code.h"
#include <time.h>

// Only there in the whole program, not in small tests
extern Email *email_get(int id) __attribute__((weak));
extern bool html_to_text(const char *html, size_t n, Buf *out) __attribute__((weak)); // false: its box was lost

// ── Header fields ───────────────────────────────────────────────
typedef struct { Buf *out; int col; } Line;
static void put(Line *l, const char *s, size_t n) { buf_add(l->out, s, n); l->col += (int)n; }
static void fold(Line *l) { buf_str(l->out, "\r\n "); l->col = 1; }
static bool ascii_only(const char *s) { for (; *s; s++) if ((u8)*s >= 0x7F || (u8)*s < 32) return false; return true; }
static bool q_safe(u8 c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || strchr("!*+-/", c); } // allowed in names too
static char *clean(const char *s) {
    Buf b = {0};
    mime_clean(s, &b);
    return b.p;
}
static void put_words(Line *l, const char *s) { // as encoded words, characters kept whole
    size_t n = strlen(s), q = 0;
    for (size_t i = 0; i < n; i++) q += q_safe((u8)s[i]) || s[i] == ' ' ? 1 : 3;
    bool base64 = q > (n + 2) / 3 * 4;
    bool first = true;
    for (size_t i = 0; i < n;) {
        if (!first) fold(l);
        int room = 75 - 12 - (l->col > 45 ? 0 : l->col); // the text of one word
        if (l->col > 45) { fold(l); room = 62; }
        size_t e = i;
        int used = 0;
        while (e < n) {
            size_t k = (size_t)utf8_after(s, (int)n, (int)e);
            int w = 0;
            if (base64) used = (int)((k - i + 2) / 3 * 4);
            else for (size_t j = e; j < k; j++) w += q_safe((u8)s[j]) || s[j] == ' ' ? 1 : 3;
            if (used + w > room && e > i) break;
            used += w;
            e = k;
        }
        Buf w = {0};
        buf_str(&w, base64 ? "=?UTF-8?B?" : "=?UTF-8?Q?");
        if (base64) mime_b64_lines(s + i, e - i, "", &w);
        else for (size_t j = i; j < e; j++) {
            if (s[j] == ' ') buf_ch(&w, '_');
            else if (q_safe((u8)s[j])) buf_ch(&w, s[j]);
            else buf_fmt(&w, "=%02X", (u8)s[j]);
        }
        buf_str(&w, "?=");
        put(l, w.p, w.n);
        buf_free(&w);
        i = e;
        first = false;
    }
}
static void put_text(Line *l, const char *s) { // free text, folded at its spaces
    size_t longest = 0;
    for (const char *w = s; *w;) { size_t n = strcspn(w, " "); longest = MAX(longest, n); w += n + (w[n] == ' '); }
    if (!ascii_only(s) || strstr(s, "=?") || longest > 900 || str_ends(s, " ")) { put_words(l, s); return; }
    while (*s) {
        size_t sp = strspn(s, " "), n = sp + strcspn(s + sp, " ");
        if (sp && l->col + (int)n > 76 && l->col > 1) { buf_str(l->out, "\r\n"); l->col = 0; }
        put(l, s, n);
        s += n;
    }
}
static void header(Buf *out, const char *name, const char *value) {
    char *v = clean(value);
    if (*v) {
        Line l = {out, 0};
        put(&l, name, strlen(name));
        put(&l, ": ", 2);
        put_text(&l, v);
        buf_str(out, "\r\n");
    }
    free(v);
}
// RFC 3492: a name in other letters becomes xn--…
static void punycode(const char *s, size_t n, Buf *out) {
    u32 cp[64];
    int count = 0;
    for (const char *p = s, *end = s + n; p < end && count < 64;) cp[count++] = cp_lower(utf8_next(&p, end));
    u32 basic = 0, code = 128, delta = 0, bias = 72;
    buf_str(out, "xn--");
    for (int i = 0; i < count; i++) if (cp[i] < 128) { buf_ch(out, (char)cp[i]); basic++; }
    u32 done = basic;
    if (basic) buf_ch(out, '-');
    while (done < (u32)count) {
        u32 next = UINT32_MAX;
        for (int i = 0; i < count; i++) if (cp[i] >= code) next = MIN(next, cp[i]);
        delta += (next - code) * (done + 1);
        code = next;
        for (int i = 0; i < count; i++) {
            if (cp[i] < code) delta++;
            if (cp[i] != code) continue;
            u32 q = delta;
            for (u32 k = 36;; k += 36) {
                u32 t = k <= bias ? 1 : k >= bias + 26 ? 26 : k - bias;
                if (q < t) break;
                u32 d = t + (q - t) % (36 - t);
                buf_ch(out, (char)(d < 26 ? 'a' + d : '0' + d - 26));
                q = (q - t) / (36 - t);
            }
            buf_ch(out, (char)(q < 26 ? 'a' + q : '0' + q - 26));
            delta = done == basic ? delta / 700 : delta / 2;
            delta += delta / (done + 1);
            for (bias = 0; delta > 455; bias += 36) delta /= 35;
            bias += 36 * delta / (delta + 38);
            delta = 0;
            done++;
        }
        delta++;
        code++;
    }
}
char *mime_wire_address(const char *email) {
    Buf b = {0};
    buf_add(&b, "", 0);
    char *s = clean(email), *at = strrchr(s, '@');
    bool quoted = *s == '"';
    for (char *p = s; *p && p != at; p++) if (quoted || !strchr(" <>,;:()[]\\\"", *p)) buf_ch(&b, *p);
    if (at) {
        buf_ch(&b, '@');
        for (char *p = at + 1; *p;) {
            size_t n = strcspn(p, ".");
            char *label = xstrndup(p, n);
            if (!ascii_only(label) && n < 200) punycode(p, n, &b);
            else for (size_t i = 0; i < n; i++) if (!strchr(" <>,;()\\\"", p[i])) buf_ch(&b, p[i]);
            free(label);
            p += n;
            if (*p == '.') { buf_ch(&b, '.'); p++; }
        }
    }
    free(s);
    return b.p;
}
static void put_addrs(Buf *out, const char *name, const Addrs *a) {
    Line l = {out, 0};
    bool any = false;
    for (int i = 0; i < a->n; i++) {
        char *mail = mime_wire_address(a->v[i].email), *who = clean(a->v[i].name);
        if (*mail) {
            if (!any) { put(&l, name, strlen(name)); put(&l, ": ", 2); }
            else {
                put(&l, ",", 1);
                if (l.col + (int)MIN(strlen(who), 60) + (int)strlen(mail) + 6 > 76) fold(&l);
                else put(&l, " ", 1);
            }
            any = true;
            bool named = *who && !str_ieq(who, mail);
            if (named) {
                bool simple = ascii_only(who) && !strstr(who, "=?") && strlen(who) < 64;
                if (!simple) put_words(&l, who);
                else if (strpbrk(who, "()<>[]:;@\\,.\"")) {
                    put(&l, "\"", 1);
                    for (const char *s = who; *s; s++) { if (*s == '"' || *s == '\\') put(&l, "\\", 1); put(&l, s, 1); }
                    put(&l, "\"", 1);
                } else put(&l, who, strlen(who));
                if (l.col + (int)strlen(mail) + 3 > 76) fold(&l);
                else put(&l, " ", 1);
                put(&l, "<", 1);
            }
            put(&l, mail, strlen(mail));
            if (named) put(&l, ">", 1);
        }
        free(mail);
        free(who);
    }
    if (any) buf_str(out, "\r\n");
}
static void put_date(Buf *out, i64 t) {
    static const char *const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    time_t tt = (time_t)t;
    struct tm tm = {0};
    localtime_r(&tt, &tm);
    long off = tm.tm_gmtoff / 60;
    buf_fmt(out, "Date: %s, %d %s %d %02d:%02d:%02d %c%02ld%02ld\r\n", days[tm.tm_wday], tm.tm_mday, months[tm.tm_mon], tm.tm_year + 1900,
            tm.tm_hour, tm.tm_min, tm.tm_sec, off < 0 ? '-' : '+', labs(off) / 60, labs(off) % 60);
}
static void put_ids(Buf *out, const char *name, const char *ids, const char *more) { // bare or in brackets, ours are written with them
    Line l = {out, 0};
    bool any = false;
    const char *last = NULL;
    for (int pass = 0; pass < 2; pass++) {
        for (const char *s = pass ? more : ids; s && *s;) {
            s += strspn(s, " \t\r\n<>,");
            size_t n = strcspn(s, " \t\r\n<>,");
            if (!n) break;
            if (pass && last && !strncmp(last, s, n) && strchr(" \t\r\n<>,", last[n])) { s += n; continue; }
            if (!any) { put(&l, name, strlen(name)); put(&l, ":", 1); }
            if (any && l.col + (int)n + 3 > 76) { buf_str(out, "\r\n"); l.col = 0; }
            put(&l, " <", 2);
            put(&l, s, n);
            put(&l, ">", 1);
            any = true;
            last = s;
            s += n;
        }
    }
    if (any) buf_str(out, "\r\n");
}

// ── Bodies ──────────────────────────────────────────────────────
static int cp_count(const char *s, size_t n) { int c = 0; for (size_t i = 0; i < n; i++) c += ((u8)s[i] & 0xC0) != 0x80; return c; }
static void flow(const char *s, Buf *out) { // format=flowed: soft line ends after a space
    for (const char *p = s; *p;) {
        size_t n = strcspn(p, "\n"), full = n;
        if (n && p[n - 1] == '\r') n--;
        size_t depth = 0;
        const char *q = p, *end = p + n;
        while (q < end && (*q == '>' || (*q == ' ' && depth && q + 1 < end && q[1] == '>'))) depth += *q == '>', q++;
        if (depth && q < end && *q == ' ') q++;
        bool sig = end - q == 3 && !memcmp(q, "-- ", 3);
        if (!sig) while (end > q && end[-1] == ' ') end--;
        do {
            for (size_t i = 0; i < depth; i++) buf_ch(out, '>');
            if (depth || *q == ' ' || *q == '>' || (end - q >= 5 && !memcmp(q, "From ", 5))) if (!sig || depth) buf_ch(out, ' ');
            const char *cut = end;
            if (cp_count(q, (size_t)(end - q)) + (int)depth > 76) { // the last space that fits, else the first one
                int c = (int)depth + 1;
                cut = NULL;
                for (const char *t = q; t < end; t++) {
                    if (((u8)*t & 0xC0) != 0x80) c++;
                    if (*t == ' ' && t + 1 < end && t[1] != ' ' && (c <= 74 || !cut) && !(t - q == 2 && !memcmp(q, "--", 2))) cut = t + 1; // "-- " alone on a line would begin the signature
                    if (c > 74 && cut) break;
                }
                if (!cut) cut = end;
            }
            buf_add(out, q, (size_t)(cut - q));
            buf_str(out, "\r\n");
            q = cut;
        } while (q < end);
        p += full + (p[full] == '\n');
    }
}
static const char *encoding_for(const char *p, size_t n) {
    size_t high = 0, line = 0, longest = 0;
    bool from = false;
    for (size_t i = 0; i < n; i++) {
        high += (u8)p[i] >= 0x7F || (!p[i]);
        if (p[i] == '\n') { longest = MAX(longest, line); line = 0; } else line++;
        from |= !line && n - i > 5 && !memcmp(p + i + 1, "From ", 5);
    }
    longest = MAX(longest, line);
    return high * 6 > n ? "base64" : high || longest > 900 || from ? "quoted-printable" : "7bit";
}
static void crlf(const char *p, size_t n, Buf *out) {
    size_t from = 0;
    for (size_t i = 0; i < n; i++) {
        if (p[i] != '\n' && p[i] != '\r') continue;
        buf_add(out, p + from, i - from);
        buf_str(out, "\r\n");
        if (p[i] == '\r' && i + 1 < n && p[i + 1] == '\n') i++;
        from = i + 1;
    }
    buf_add(out, p + from, n - from);
}
static void text_part(Buf *out, const char *type, const char *p, size_t n, const char *extra) {
    Buf t = {0};
    crlf(p, n, &t);
    if (!t.n || t.p[t.n - 1] != '\n') buf_str(&t, "\r\n");
    const char *enc = encoding_for(t.p, t.n);
    buf_fmt(out, "Content-Type: %s; charset=utf-8%s\r\nContent-Transfer-Encoding: %s\r\n\r\n", type, extra, enc);
    if (*enc == 'b') mime_b64_lines(t.p, t.n, "\r\n", out);
    else if (*enc == 'q') mime_qp_lines(t.p, t.n, out);
    else buf_add(out, t.p, t.n);
    buf_free(&t);
}
static void put_name(Buf *out, const char *param, const char *name) { // RFC 2231, in pieces when long
    if (ascii_only(name) && !strstr(name, "=?") && strlen(name) < 60) {
        buf_fmt(out, ";\r\n %s=\"", param);
        for (const char *s = name; *s; s++) { if (*s == '"' || *s == '\\') buf_ch(out, '\\'); buf_ch(out, *s); }
        buf_ch(out, '"');
        return;
    }
    Buf e = {0};
    for (const u8 *s = (const u8 *)name; *s; s++) {
        if ((*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'z') || strchr("-._~", *s)) buf_ch(&e, (char)*s);
        else buf_fmt(&e, "%%%02X", *s);
    }
    if (e.n < 55) buf_fmt(out, ";\r\n %s*=UTF-8''%s", param, e.p);
    else for (size_t i = 0, k = 0; i < e.n; k++) {
        size_t n = MIN(e.n - i, 54);
        if (i + n < e.n) for (int b = 1; b <= 2; b++) if (e.p[i + n - (size_t)b] == '%') { n -= (size_t)b; break; }
        buf_fmt(out, ";\r\n %s*%zu*=%s%.*s", param, k, k ? "" : "UTF-8''", (int)n, e.p + i);
        i += n;
    }
    buf_free(&e);
}
static u64 marks; // in a box, which may not ask for chance: what they are made of, one after the other. 0: of chance
void mime_marks(u64 seed) { marks = seed; }
static void boundary_new(char out[40]) {
    u8 r[12];
    if (marks) memcpy(r, &marks, 8), memcpy(r + 8, &(u32){(u32)(marks >> 7)}, 4), marks = hash_bytes(&marks, sizeof marks, 1) | 1;
    else random_bytes(r, sizeof r);
    memcpy(out, "=_", 3); // cannot occur in quoted-printable or base64
    for (int i = 0; i < 12; i++) snprintf(out + 2 + i * 2, 3, "%02x", r[i]);
}
static bool safe_type(const char *t) {
    const char *slash = t ? strchr(t, '/') : NULL;
    if (!slash || slash == t || !slash[1] || strlen(t) > 120) return false;
    for (const char *s = t; *s; s++) if (!((*s >= '0' && *s <= '9') || ((*s | 32) >= 'a' && (*s | 32) <= 'z') || strchr("/.+-_", *s))) return false;
    return true;
}
extern bool draft_bytes(const OutFile *f, Buf *out) __attribute__((weak)); // mail/draft_json.h: the one door. Single tests go without
static bool file_part(Buf *out, const OutFile *f, bool embedded) { // false: it could not be read, or it is not the one that was attached
    bool whole = true;
    Buf own = {0};
    const Buf *data = &f->data;
    if (!f->data.n && (f->path || f->was)) { whole = draft_bytes && draft_bytes(f, &own) && (!f->size || own.n == f->size); data = &own; }
    const char *slash = f->path ? strrchr(f->path, '/') : NULL;
    char *name = clean(f->name && *f->name ? f->name : slash ? slash + 1 : "");
    const char *type = safe_type(f->type) && !str_starts(f->type, "multipart/") ? f->type : mime_type_of(name);
    if (!type) type = "application/octet-stream";
    // A message goes as it is; it may not be encoded again (RFC 2046, 5.2.1)
    bool letter = str_ieq(type, "message/rfc822"), high = false;
    if (letter) {
        size_t line = 0;
        for (size_t i = 0; i < data->n; i++) {
            high |= (u8)data->p[i] >= 0x80;
            line = data->p[i] == '\n' ? 0 : line + 1;
            if (line > 990 || !data->p[i]) letter = false;
        }
        if (!letter) type = "application/octet-stream";
    }
    buf_fmt(out, "Content-Type: %s", type);
    if (*name) put_name(out, "name", name);
    buf_fmt(out, "\r\nContent-Disposition: %s", embedded ? "inline" : "attachment");
    if (*name) put_name(out, "filename", name);
    buf_str(out, "\r\n");
    if (f->cid && *f->cid) {
        char *id = clean(f->cid);
        buf_str(out, "Content-ID: <");
        for (char *s = id; *s; s++) if (!strchr("<> ", *s)) buf_ch(out, *s);
        buf_str(out, ">\r\n");
        free(id);
    }
    buf_fmt(out, "Content-Transfer-Encoding: %s\r\n\r\n", letter ? high ? "8bit" : "7bit" : "base64");
    if (letter) { crlf(data->p, data->n, out); buf_str(out, "\r\n"); }
    else mime_b64_lines(data->p, data->n, "\r\n", out);
    free(name);
    buf_free(&own);
    return whole;
}

// ── The message ─────────────────────────────────────────────────
static bool in_text(const Draft *d, const OutFile *f) {
    if (d->plain || !d->html || !f->cid || !*f->cid) return false;
    const char *s = strstr(d->html, "cid:");
    for (; s; s = strstr(s + 4, "cid:")) if (str_starts(s + 4, f->cid)) return true;
    return false;
}
static void put_html(Buf *out, const Draft *d, int *bad) {
    int images = 0;
    char b[40];
    for (int i = 0; i < d->files.n; i++) images += in_text(d, &d->files.v[i]);
    if (!images) { text_part(out, "text/html", d->html, strlen(d->html), ""); return; }
    boundary_new(b);
    buf_fmt(out, "Content-Type: multipart/related; type=\"text/html\";\r\n boundary=\"%s\"\r\n\r\n--%s\r\n", b, b);
    text_part(out, "text/html", d->html, strlen(d->html), "");
    for (int i = 0; i < d->files.n; i++) {
        if (!in_text(d, &d->files.v[i])) continue;
        buf_fmt(out, "\r\n--%s\r\n", b);
        if (!file_part(out, &d->files.v[i], true)) *bad = i;
    }
    buf_fmt(out, "\r\n--%s--\r\n", b);
}
static void put_body(Buf *out, const Draft *d, int *bad) {
    bool html = !d->plain && d->html && *d->html;
    Buf text = {0}, flowed = {0};
    if (d->text && *d->text) buf_str(&text, d->text);
    else if (d->html && *d->html) {
        if (!html_to_text || !html_to_text(d->html, strlen(d->html), &text)) html_words(d->html, strlen(d->html), &text);
    }
    Buf valid = {0}; // whatever the editor held, what goes out is UTF-8
    charset_to_utf8("utf-8", text.p ? text.p : "", text.n, &valid);
    flow(valid.p, &flowed);
    if (!flowed.p) buf_add(&flowed, "", 0);
    if (html) {
        char b[40];
        boundary_new(b);
        buf_fmt(out, "Content-Type: multipart/alternative; boundary=\"%s\"\r\n\r\n--%s\r\n", b, b);
        text_part(out, "text/plain", flowed.p, flowed.n, "; format=flowed");
        buf_fmt(out, "\r\n--%s\r\n", b);
        put_html(out, d, bad);
        buf_fmt(out, "\r\n--%s--\r\n", b);
    } else text_part(out, "text/plain", flowed.p, flowed.n, "; format=flowed");
    buf_free(&text); buf_free(&valid); buf_free(&flowed);
}
static int entity(const Draft *d, const Buf *answer, Buf *out) { // all but the head
    int bad = -1, attached = 0;
    for (int i = 0; i < d->files.n; i++) attached += !in_text(d, &d->files.v[i]);
    char b[40];
    boundary_new(b);
    if (answer) {
        buf_fmt(out, "Content-Type: multipart/alternative; boundary=\"%s\"\r\n\r\n--%s\r\n", b, b);
        put_body(out, d, &bad);
        buf_fmt(out, "\r\n--%s\r\n", b);
        text_part(out, "text/calendar; method=REPLY", answer->p, answer->n, "");
        buf_fmt(out, "\r\n--%s--\r\n", b);
    } else if (attached) {
        buf_fmt(out, "Content-Type: multipart/mixed; boundary=\"%s\"\r\n\r\n--%s\r\n", b, b);
        put_body(out, d, &bad);
        for (int i = 0; i < d->files.n; i++) {
            if (in_text(d, &d->files.v[i])) continue;
            buf_fmt(out, "\r\n--%s\r\n", b);
            if (!file_part(out, &d->files.v[i], false)) bad = i;
        }
        buf_fmt(out, "\r\n--%s--\r\n", b);
    } else put_body(out, d, &bad);
    return bad;
}
static int build(const Draft *d, const Identity *from, const Buf *answer, Buf *out) {
    Addrs me = {0};
    if (from) vec_push(&me, ((Addr){from->name, from->email}));
    put_date(out, d->send_at ? d->send_at : (i64)time(NULL));
    put_addrs(out, "From", &me);
    put_addrs(out, "Reply-To", &d->reply_to); // that of the sender stands there already, where one can see it (letter_answers_to)
    put_addrs(out, "To", &d->to);
    put_addrs(out, "Cc", &d->cc);
    put_addrs(out, "Bcc", &d->bcc);
    header(out, "Subject", d->subject);
    u8 r[16];
    random_bytes(r, sizeof r);
    char *mail = mime_wire_address(from ? from->email : ""), *at = strrchr(mail, '@');
    buf_str(out, "Message-ID: <");
    for (int i = 0; i < 16; i++) buf_fmt(out, "%02x", r[i]);
    buf_fmt(out, "@%s>\r\n", at && at[1] ? at + 1 : "localhost");
    const Email *parent = d->reply_to_email && email_get ? email_get(d->reply_to_email) : NULL;
    if (parent && parent->message_id && *parent->message_id) {
        put_ids(out, "In-Reply-To", parent->message_id, NULL);
        const char *refs = parent->references && *parent->references ? parent->references : parent->in_reply_to;
        put_ids(out, "References", refs, parent->message_id);
    }
    if (d->priority) buf_fmt(out, "Importance: %s\r\nX-Priority: %d\r\n", d->priority > 0 ? "high" : "low", d->priority > 0 ? 1 : 5);
    if (d->ask_receipt) put_addrs(out, "Disposition-Notification-To", &me);
    buf_str(out, "MIME-Version: 1.0\r\n");
    free(mail);
    vec_free(&me);
    return entity(d, answer, out);
}
int mime_build(const Draft *d, const Identity *from, Buf *out) { return build(d, from, NULL, out); }
void mime_build_answer(const Draft *d, const Identity *from, const Buf *ics, Buf *out) { build(d, from, ics, out); }
void mime_head_found(const Draft *d, const Addr *from, const char *ids[3], Buf *out) {
    static const char *const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"}, *const names[3] = {"Message-ID", "In-Reply-To", "References"};
    const Addrs who = {.v = (Addr *)from, .n = 1};
    int y, m, day;
    const i64 days = floor_div(d->send_at, 86400);
    const int s = (int)(d->send_at - days * 86400);
    civil_from(days, &y, &m, &day);
    if (d->send_at) buf_fmt(out, "Date: %d %s %04d %02d:%02d:%02d +0000\r\n", day, months[m - 1], CLAMP(y, 1, 9999), s / 3600, s / 60 % 60, s % 60);
    put_addrs(out, "From", &who); put_addrs(out, "To", &d->to); put_addrs(out, "Cc", &d->cc); put_addrs(out, "Bcc", &d->bcc);
    header(out, "Subject", d->subject);
    for (int i = 0; i < 3; i++) put_ids(out, names[i], ids[i], NULL);
    if (d->priority) buf_fmt(out, "Importance: %s\r\n", d->priority > 0 ? "high" : "low");
    buf_str(out, "MIME-Version: 1.0\r\n");
}
void mime_body_found(const Draft *d, Buf *out) { entity(d, NULL, out); }
