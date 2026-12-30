// The three parts of a letter as strings: taken apart, put together, from HTML to text and back. Nothing here knows of editors or of the
// mailbox, so that a fuzzer can have it (tests/letter/fuzz.sh split).
// The rule: what letter_join writes letter_split gives back, the same three parts, whatever stood in them. Else words of a stranger, kept in a
// draft, would be the person's own the next time it is opened, and go out so (359). So nothing stands beside anything else that is not closed
#include "app/compose.h"
#include "mail/model.h"
#include "pim/mime_code.h"

// ── The parts of a draft ────────────────────────────────────────
// Where they are says the scan in mail/plain.c. Here the pieces are only cut out, to the byte: nothing in this file reads HTML
bool letter_is_blank_html(const char *s) { return !s || html_is_blank(s, strlen(s)); }
// sig is NULL when the letter says nothing about one; "" when it was taken out
void letter_split(const char *html, char **body, char **sig, char **quote) {
    if (!html) html = "";
    size_t n = strlen(html);
    HtmlPart s, q;
    html_parts(html, n, &s, &q);
    *sig = s.end ? xstrndup(html + s.in, s.in_end - s.in) : NULL;
    *quote = xstrndup(html + q.at, q.end - q.at);
    const HtmlPart *first = s.at <= q.at ? &s : &q, *second = first == &s ? &q : &s;
    Buf b = {0}; // whatever is neither of them
    buf_str(&b, "");
    if (first->end) buf_add(&b, html, first->at);
    size_t from = first->end;
    if (second->end) buf_add(&b, html + from, second->at - from), from = second->end;
    buf_add(&b, html + from, n - from);
    *body = b.p;
}
// Plain text: "-- " begins the signature, "> " the quotation, with the line that introduces it, or a letter that is passed on.
// Where it is in doubt whose words they are, they are the other person's
static const char *passed_on(const char *text) { // the line "Forwarded message", with "From: " under it. Written from HTML there may be an empty line between
    static const char head[] = "Forwarded message\n";
    for (const char *p = text; (p = strstr(p, head)); p++) if ((p == text || p[-1] == '\n') && str_starts(p + sizeof head - 1 + strspn(p + sizeof head - 1, "\n"), "From: ")) return p;
    return NULL;
}
void letter_split_text(const char *t, char **body, char **sig, char **quote) {
    char *text = xstrdup(t ? t : ""), *to = text;
    for (const char *f = text; *f; *to++ = *f++) if (*f == '\n') while (to > text && to[-1] == '\r') to--; // CR LF, as another program may give it back
    *to = 0;
    const char *q = str_starts(text, ">") ? text : NULL, *end = to;
    if (!q && (q = strstr(text, "\n>"))) q++;
    if (q && q > text) { // "On Monday Ana wrote:"
        const char *l = q - 1;
        while (l > text && l[-1] == '\n') l--;
        if (l > text && l[-1] == ':') {
            while (l > text && l[-1] != '\n') l--;
            q = l;
        }
    }
    const char *p = passed_on(text); // everything from this line on is somebody else's, whatever stands in it
    if (p && (!q || p < q)) q = p;
    const char *stop = q ? q : end, *sg = str_starts(text, "-- \n") ? text : NULL;
    for (const char *k = text; (k = strstr(k, "\n-- \n")) && k + 1 < stop; k++) sg = k + 1; // the last: a letter may have such a line itself
    if (sg && sg >= stop) sg = NULL;
    *sig = sg ? xstrndup(sg + 4, (size_t)MAX(stop - sg - 4, 0)) : NULL;
    const char *b_end = sg ? sg : stop;
    while (b_end > text && b_end[-1] == '\n') b_end--;
    *body = xstrndup(text, (size_t)(b_end - text));
    *quote = xstrdup(q ? q : "");
    if (*sig) for (size_t n = strlen(*sig); n && (*sig)[n - 1] == '\n'; n--) (*sig)[n - 1] = 0;
    free(text);
}
// A quotation that is to stand in plain text: if it would not be read back whole, each of its lines gets the sign. Takes q
char *quote_sure(char *q) {
    if (!*q) return q;
    bool sure = true;
    for (int with = 0; with < 2 && sure; with++) {
        char *b, *s, *back;
        Buf t = {0};
        buf_fmt(&t, "a\n\n%s%s", with ? "-- \nb\n\n" : "", q);
        letter_split_text(t.p, &b, &s, &back);
        sure = !strcmp(b, "a") && (with ? s && !strcmp(s, "b") : !s) && !strcmp(back, q);
        buf_free(&t); free(b); free(s); free(back);
    }
    if (sure) return q;
    Buf out = {0};
    for (const char *l = q; *l;) {
        const char *e = strchrnul(l, '\n');
        size_t n = (size_t)(e - l);
        while (*e && n && l[n - 1] == '\r') n--;
        buf_str(&out, *l == '>' || !n ? ">" : "> ");
        buf_add(&out, l, n);
        if (*e) buf_ch(&out, '\n');
        l = *e ? e + 1 : e;
    }
    free(q);
    return out.p;
}

// ── From HTML to text and back ──────────────────────────────────
// Read by something that may be lost on the way. False: it was, and nothing has been written; that says nothing about the words
static bool words_of(const char *html, size_t n, Buf *out) {
    return html_to_text(html, n, out);
}
bool (*letter_words)(const char *html, size_t n, Buf *out) = words_of;
_Thread_local double letter_lost; // until when. Each thread for itself: the one for long quotations waits longer
char *to_text(const char *html) {
    char *whole = raw_packed(html) ? raw_open(html) : NULL; // the words of the letter, not of its source
    Buf b = {0};
    if (whole) html = whole;
    buf_str(&b, "");
    // Never empty because of that: an empty text would take the place of what somebody wrote. The rough one has every word
    // It may have taken seconds until it was given up: for a while it is not asked again, a letter has several pieces
    if (now_s() < letter_lost || !letter_words(html, strlen(html), &b)) {
        if (now_s() >= letter_lost) letter_lost = now_s() + 10;
        b.n = 0;
        html_words(html, strlen(html), &b);
    }
    while (b.n && (b.p[b.n - 1] == '\n' || b.p[b.n - 1] == ' ')) b.p[--b.n] = 0;
    free(whole);
    return b.p;
}
// The quotation as "> " lines under the line that introduces it
char *quote_to_text(const char *html) {
    HtmlPart q;
    if (!html_element(html, strlen(html), "blockquote", &q)) return to_text(html);
    char *head = xstrndup(html, q.at), *mid = xstrndup(html + q.in, q.in_end - q.in);
    char *a = to_text(head), *b = to_text(mid), *c = to_text(html + q.end);
    Buf out = {0};
    buf_str(&out, a);
    if (*a) buf_ch(&out, '\n');
    for (const char *l = b; *l;) {
        const char *e = strchrnul(l, '\n');
        buf_str(&out, *l == '>' ? ">" : "> ");
        buf_add(&out, l, (size_t)(e - l));
        buf_ch(&out, '\n');
        l = *e ? e + 1 : e;
    }
    if (*c) { buf_ch(&out, '\n'); buf_str(&out, c); }
    while (out.n && out.p[out.n - 1] == '\n') out.p[--out.n] = 0;
    free(head), free(mid), free(a), free(b), free(c);
    return out.p ? out.p : xstrdup("");
}
void lines_to_html(const char *text, Buf *out) {
    buf_str(out, "");
    for (const char *l = text; *l;) {
        const char *e = strchrnul(l, '\n');
        buf_str(out, "<div>");
        if (e == l) buf_str(out, "<br>");
        else html_escape(out, l, (int)(e - l));
        buf_str(out, "</div>");
        l = *e ? e + 1 : e;
    }
}
char *quote_to_html(const char *text) {
    Buf b = {0};
    const char *p = text;
    buf_str(&b, "<div class=\"fosta-quote\">");
    while (*p && *p != '>') {
        const char *e = strchrnul(p, '\n');
        if (e > p) { buf_str(&b, "<div>"); html_escape(&b, p, (int)(e - p)); buf_str(&b, "</div>"); }
        p = *e ? e + 1 : e;
    }
    buf_str(&b, "<blockquote type=\"cite\">");
    while (*p) {
        const char *e = strchrnul(p, '\n'), *s = p;
        if (*s == '>') s++;
        if (*s == ' ') s++;
        buf_str(&b, "<div>");
        if (s >= e) buf_str(&b, "<br>");
        else html_escape(&b, s, (int)(e - s));
        buf_str(&b, "</div>");
        p = *e ? e + 1 : e;
    }
    buf_str(&b, "</blockquote></div>");
    return b.p;
}

// ── Together again ──────────────────────────────────────────────
// Some HTML as it may stand beside other HTML: the same bytes when it is closed, else cleaned in the box. When that is lost, a quotation is
// packed whole, to be cleaned before it goes to anybody (400), and what is ours gives its words. rough: the box was lost, so it has to be tried again
static char *seal(const char *html, bool marks, bool *rough) {
    size_t n = strlen(html);
    if (html_closed(html, n, marks)) return xstrdup(html);
    Buf b = {0};
    bool asked = now_s() >= letter_lost, clean = asked && html_sanitize(html, n, &b);
    if (asked && !clean) letter_lost = now_s() + 10;
    if (clean && b.p && html_closed(b.p, b.n, marks) && (html_has_words(b.p, b.n) || !html_has_words(html, n))) return b.p;
    if (!clean && rough) *rough = true;
    b.n = 0;
    if (!clean && marks) {
        char *whole = raw_open(html);
        raw_pack(whole, &b);
        free(whole);
        return b.p;
    }
    html_words(html, n, &b);
    Buf out = {0};
    lines_to_html(b.p ? b.p : "", &out);
    buf_free(&b);
    return out.p;
}
static char *quote_seal(const char *quote, bool *rough);
char *letter_seal_quote(const char *quote, bool *rough) {
    if (!raw_packed(quote)) return quote_seal(quote, rough);
    char *own = xstrdup(quote), *s; // from an earlier time: is the box there now?
    bool asked = now_s() >= letter_lost, clean = asked && raw_clean(&own);
    if (asked && !clean) letter_lost = now_s() + 10;
    if (!clean && rough) *rough = true;
    s = quote_seal(own, rough);
    free(own);
    return s;
}
static char *quote_seal(const char *quote, bool *rough) {
    size_t n = strlen(quote);
    HtmlPart sig, q;
    html_parts(quote, n, &sig, &q);
    bool ours = q.ours && !q.at;
    if (ours && q.end == n && html_closed(quote, n, true)) return xstrdup(quote);
    size_t end = q.end == n ? q.in_end : n; // what stands behind its end goes inside: nothing of it may be lost
    char *in = ours ? xstrndup(quote + q.in, end - q.in) : xstrdup(quote), *s = seal(in, true, rough);
    Buf b = {0};
    buf_fmt(&b, "<div class=\"fosta-quote\">%s</div>", s);
    free(in), free(s);
    return b.p;
}
void letter_join(const char *body, const char *sig, const char *quote, Buf *out) {
    char *b = seal(body, false, NULL), *s = seal(sig, false, NULL), *q = quote ? letter_seal_quote(quote, NULL) : NULL;
    buf_str(out, b);
    buf_fmt(out, "<div class=\"fosta-signature\">%s</div>", s); // it stays even when empty: it says that the signature is settled
    if (q) buf_str(out, q);
    free(b), free(s), free(q);
}
