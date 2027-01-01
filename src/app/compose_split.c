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
static const char *says_who(const char *text, const char *before) { // the last line "On ... wrote:" above it, after an empty one: as we write it, and most others in English. Somebody may have answered right under it
    const char *found = NULL;
    for (const char *l = text, *e; l < before; l = e + 1) {
        e = strchrnul(l, '\n');
        if (!*e) break;
        if (e - l > 12 && str_starts(l, "On ") && !memcmp(e - 7, " wrote:", 7) && strcspn(l, "0123456789") < (size_t)(e - l) && (l == text || (l - text > 1 && l[-2] == '\n'))) found = l;
    }
    return found;
}
// Has somebody answered between the lines of this quotation? Then his signature stands behind it: what comes after "-- " counts as signature with everybody (761)
bool quote_answered(const char *q) {
    if (strstr(q, "Forwarded message")) return false; // there nothing has a sign
    const char *l = *q == '>' ? q : strstr(q, "\n>");
    for (const char *e; l && *l; l = *e ? e + 1 : e) {
        if (*l == '\n') l++;
        e = strchrnul(l, '\n');
        if (*l != '>' && strspn(l, " \t") < (size_t)(e - l)) return true;
    }
    const char *who = says_who(q, strchrnul(q, 0)), *behind = who ? strchrnul(who, '\n') : NULL; // or right under the line that says whose it is
    return behind && *behind && behind[1] != '>' && behind[1 + strspn(behind + 1, "\n")] != '>' && behind[1 + strspn(behind + 1, "\n")];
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
        if (!str_starts(q, "On ")) { const char *who = says_who(text, q); if (who) q = who; }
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
    if (!sg && q) { // behind the quotation: only where the words before it are the person's own as well
        char *last = NULL;
        for (char *k = *quote; (k = strstr(k, "\n\n-- \n")); k++) last = k;
        if (last && !strstr(last + 6, "\n>")) {
            *last = 0;
            if (quote_answered(*quote)) *sig = xstrdup(last + 6);
            else *last = '\n';
        }
    }
    if (*sig) for (size_t n = strlen(*sig); n && (*sig)[n - 1] == '\n'; n--) (*sig)[n - 1] = 0;
    free(text);
}
// A quotation that is to stand in plain text: if it would not be read back whole, each of its lines gets the sign. Takes q
static bool reads_back(const char *q) {
    bool sure = true;
    for (int with = 0; with < 2 && sure; with++) {
        char *b, *s, *back;
        Buf t = {0};
        buf_fmt(&t, "a\n\n%s%s", with ? "-- \nb\n\n" : "", q);
        letter_split_text(t.p, &b, &s, &back);
        sure = !strcmp(b, "a") && (with ? s && !strcmp(s, "b") : !s) && !strcmp(back, q);
        buf_free(&t); free(b); free(s); free(back);
    }
    return sure;
}
static size_t signs_of(const char *l) { size_t n = 0; while (l[n] == '>' || (n && l[n] == ' ' && l[n + 1] == '>')) n++; return n + (n && l[n] == ' '); }
// Their lines, without the signs: those that had one, or all of them in a letter that is passed on. Each is there as often as they wrote it
typedef struct { u64 is; int left; } Theirs;
static int by_line(const void *a, const void *b) { const u64 x = ((const Theirs *)a)->is, y = ((const Theirs *)b)->is; return (x > y) - (x < y); }
static bool take_line(Theirs *v, int n, const char *l, size_t k) { // false: they have not written it, or it has been found as often as they did
    const u64 is = hash_bytes(l, k, 7);
    int lo = 0, hi = n;
    while (lo < hi) { const int mid = (lo + hi) / 2; if (v[mid].is < is) lo = mid + 1; else hi = mid; }
    return lo < n && v[lo].is == is && v[lo].left && v[lo].left--;
}
// The same for a quotation that has been written into. was: how it was before. A line that has lost its sign is theirs and gets it again; what never had one there is
// the person's own, also when it says the same as a line of theirs that still has its sign (852)
char *quote_sure_own(char *q, const char *was) {
    if (!*q || reads_back(q)) return q;
    Vec(Theirs) v = {0};
    const bool passed = passed_on(was) != NULL;
    for (const char *w = was, *e; *w; w = *e ? e + 1 : e) {
        e = strchrnul(w, '\n');
        const size_t k = signs_of(w);
        if ((k || passed) && w + k < e) vec_push(&v, ((Theirs){.is = hash_bytes(w + k, (size_t)(e - w) - k, 7), 1}));
    }
    if (v.n) qsort(v.v, (size_t)v.n, sizeof *v.v, by_line);
    int kinds = 0;
    for (int i = 0; i < v.n; i++) if (kinds && v.v[kinds - 1].is == v.v[i].is) v.v[kinds - 1].left++; else v.v[kinds++] = v.v[i];
    v.n = kinds;
    Buf out = {0};
    for (int add = 0; add < 2; add++) for (const char *l = q, *e; *l; l = *e ? e + 1 : e) { // first those that have their sign
        e = strchrnul(l, '\n');
        const size_t n = (size_t)(e - l), k = signs_of(l);
        if (!add) { if (k && k < n) take_line(v.v, v.n, l + k, n - k); continue; }
        const bool blank = *l == ' '; // only the sign was deleted
        if (n > blank && !k && take_line(v.v, v.n, l + blank, n - blank)) buf_str(&out, blank ? ">" : "> ");
        buf_add(&out, l, n + (*e != 0));
    }
    vec_free(&v), free(q);
    return out.p;
}
char *quote_sure(char *q) {
    if (!*q || reads_back(q)) return q;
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
static void div_open(Buf *out, const char *s, size_t n) { buf_str(out, text_base_dir(s, (int)n) > 0 ? "<div dir=\"rtl\">" : "<div>"); } // it is not auto elsewhere
void lines_to_html(const char *text, Buf *out) {
    buf_str(out, "");
    for (const char *l = text; *l;) {
        const char *e = strchrnul(l, '\n');
        div_open(out, l, (size_t)(e - l));
        if (e == l) buf_str(out, "<br>");
        else html_escape(out, l, (int)(e - l));
        buf_str(out, "</div>");
        l = *e ? e + 1 : e;
    }
}
// As many quotations in each other as a line has signs. A line without any is nobody's quotation: the answer of whoever writes, or what says whose
// letter it is; so it never stands in one (752)
char *quote_to_html(const char *text) {
    enum { DEEP = 20 };
    Buf b = {0};
    int depth = 0;
    buf_str(&b, "<div class=\"fosta-quote\">");
    for (const char *p = text, *e; *p; p = *e ? e + 1 : e) {
        e = strchrnul(p, '\n');
        const char *s = p + signs_of(p);
        int signs = 0;
        for (const char *k = p; k < s; k++) signs += *k == '>';
        signs = MIN(signs, DEEP);
        for (; depth > signs; depth--) buf_str(&b, "</blockquote>");
        for (; depth < signs; depth++) buf_str(&b, "<blockquote type=\"cite\">");
        div_open(&b, s, s < e ? (size_t)(e - s) : 0);
        if (s >= e) buf_str(&b, "<br>");
        else html_escape(&b, s, (int)(e - s));
        buf_str(&b, "</div>");
    }
    for (; depth > 0; depth--) buf_str(&b, "</blockquote>");
    buf_str(&b, "</div>");
    return b.p;
}

// ── Together again ──────────────────────────────────────────────
// Some HTML as it may stand beside other HTML: the same bytes when it is closed, else cleaned in the box. When that is lost, a quotation is
// packed whole, to be cleaned before it goes to anybody (400), and what is ours gives its words. rough: the box was lost, so it has to be tried again
// foreign: another program wrote it. Closed or not, there may be in it what nobody has seen (851)
static char *seal(const char *html, bool marks, bool foreign, bool *rough) {
    size_t n = strlen(html);
    if (!foreign && html_closed(html, n, marks)) return xstrdup(html);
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
// What is the person's own, to be given back with all its looks for as long as nobody changes it. Cleaned, though it is closed: a draft of another program quotes
// strangers where we see no mark, and what they hide in a letter, or count its readers with, would go on to others and nobody would know (851). What has been
// cleaned once comes back to the byte. NULL: nothing is in it, or its box is not there just now
// lost: the last; it may be there in a moment
char *letter_kept(const char *html, bool *lost) {
    const size_t n = strlen(html);
    *lost = false;
    if (letter_is_blank_html(html)) return NULL;
    Buf b = {0};
    *lost = now_s() < letter_lost || !html_sanitize(html, n, &b);
    if (!*lost && b.p && html_closed(b.p, b.n, false) && html_has_words(b.p, b.n) == html_has_words(html, n)) return b.p;
    buf_free(&b);
    return NULL;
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
    char *in = ours ? xstrndup(quote + q.in, end - q.in) : xstrdup(quote), *s = seal(in, true, !ours, rough);
    Buf b = {0};
    buf_fmt(&b, "<div class=\"fosta-quote\">%s</div>", s);
    free(in), free(s);
    return b.p;
}
void letter_join(const char *body, const char *sig, const char *quote, Buf *out) {
    char *b = seal(body, false, false, NULL), *s = seal(sig, false, false, NULL), *q = quote ? letter_seal_quote(quote, NULL) : NULL;
    buf_str(out, b);
    buf_fmt(out, "<div class=\"fosta-signature\">%s</div>", s); // it stays even when empty: it says that the signature is settled
    if (q) buf_str(out, q);
    free(b), free(s), free(q);
}
