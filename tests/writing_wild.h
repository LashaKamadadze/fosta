// Random letters as Word, Outlook, Gmail, Apple Mail and others write them, and random work on them (ROUNDS, SEED and LOG as in test_whose_random).
// test_wild: opened as drafts, written into, answered and passed on: every word that the reader shows, and no other, stands in the editor, in the HTML and in the text.
// test_stories: writing, people, files, senders, keys and Send in any order: the outbox has what stood on the sheet in the last moment, once.
// A word: w1~, with letters of all kinds before the ~. h1~ is hidden, m1~ was written here
void cmd_type(Editor *e, const char *s, int n); void cmd_backspace(Editor *e, bool word); void cmd_delete(Editor *e, bool word); bool cmd_tab(Editor *e, bool back); void cmd_table(Editor *e, int op); const char *editor_broken(Editor *e);
enum { TB_ROW_ABOVE = 0x7E01, TB_ROW_BELOW, TB_COL_LEFT, TB_COL_RIGHT, TB_DEL_ROW, TB_DEL_COL, TB_DEL };
static int wild_wrong, wild_no; static bool simple;
static void tk(Buf *b) {
    static const char *const T[] = {"", "", "ა", "ש", "ع", "é", "👩‍👧", "á", "&ccaron;", "&lt;b&gt;", "&#1090;", "می‌خ", "&hellip;", "&Omega;", "&rsquo;s", "a&shy;b", "&zwnj;q", "&euro;"};
    buf_fmt(b, "w%d%s~", ++wild_no, T[R(COUNT(T))]);
}
static void hid(Buf *b) { static const char *const H[] = {"<div style=\"display:none\">h1~</div>", "<!-- h1~ -->", "<style>h1~{}</style>", "<!--[if mso]><p>h1~</p><![endif]-->", "<span style=\"display:none;mso-hide:all\">h1~</span>", "<title>h1~</title>", "<o:p></o:p>", "<span style=\"font-size:0;color:#fff\">h1~</span>", "<div style=\"max-height:0;overflow:hidden\">h1~</div>"}; buf_str(b, H[R(COUNT(H))]); }
static void inl(Buf *b, int d) {
    static const char *const t[][2] = {{"<b>", "</b>"}, {"<em>", "</em>"}, {"<u></u>", ""}, {"<a href=\"https://x.example/a?b=1&amp;reg=2\">", "</a>"}, {"<a name=\"_Hlk1\">", "</a>"}, {"<span style=\"font-size:11.0pt;font-family:&quot;Calibri&quot;,sans-serif;color:#1F497D\">", "</span>"},
        {"<font size=\"2\">", "</font>"}, {"<span lang=\"KA\">", "<o:p></o:p></span>"}, {"<bdo dir=\"rtl\">", "</bdo>"}, {"<label>", "</label>"}, {"<q>", "</q>"}, {"<big>", "</big>"}, {"<small>", "</small>"}, {"<abbr title=\"x\">", "</abbr>"}, {"<s>", "</s>"}, {"<sup>", "</sup>"}, {"<nobr>", "</nobr>"},
        {"<time>", "</time>"}, {"<ins>", "</ins>"}, {"<span class=\"Apple-tab-span\" style=\"white-space:pre\">\t", "</span>"}, {"<span style=\"white-space:pre-wrap\">", "\n</span>"}, {"<ruby>", "<rt>x</rt></ruby>"}, {"<a href=\"mailto:a@b.example\"><span>", "</span></a>"}, {"<unknown-tag>", "</unknown-tag>"}, {"<i><b>", "</i></b>"}};
    for (int k = 1 + R(3); k > 0; k--) {
        int i = R(COUNT(t) + 6);
        if (!R(9)) hid(b);
        while (simple && i < COUNT(t) && (!strcmp(t[i][0], "<s>") || !strcmp(t[i][0], "<sup>") || strstr(t[i][0], "href"))) i++;
        if (i < COUNT(t)) buf_str(b, t[i][0]);
        if (d < 3 && !R(4)) inl(b, d + 1); else tk(b);
        if (i < COUNT(t)) buf_str(b, t[i][1]);
        static const char *const gap[] = {" ", " ", "<br>", "<br/>\n", "\n", "&nbsp;", " &nbsp; ", "<wbr>", "", "<img src=\"https://x.example/a.png\" width=\"40\" height=\"40\">"};
        buf_str(b, gap[R(COUNT(gap))]);
    }
}
static void blk(Buf *b, int d) {
    for (int k = 1 + R(3); k > 0; k--) switch (d > 3 ? R(3) : R(27)) {
    case 0: buf_str(b, "<p class=\"MsoNormal\" style=\"margin:0cm;margin-bottom:.0001pt\">"), inl(b, 0), buf_str(b, "<o:p>&nbsp;</o:p></p>\n"); break;
    case 1: buf_str(b, "<div>"), inl(b, 0), buf_str(b, "</div>"); break;
    case 2: inl(b, 0); break;
    case 3: buf_str(b, "<div><br></div>"); break;
    case 4: buf_str(b, "<ul>"); for (int n = 1 + R(3); n; n--) { buf_str(b, "<li>"); if (R(3)) inl(b, 0); else blk(b, d + 1); if (R(3)) buf_str(b, "</li>"); if (!R(4)) buf_str(b, "<ul><li>"), inl(b, 0), buf_str(b, "</li></ul>"); } buf_str(b, "</ul>"); break;
    case 5: buf_str(b, "<ol>"), blk(b, d + 1), buf_str(b, "<li>"), blk(b, d + 1), buf_str(b, "</ol>"); break;
    case 6: buf_str(b, "<table>"); if (R(2)) buf_str(b, "<caption>"), inl(b, 0), buf_str(b, "</caption>"); buf_str(b, "<colgroup><col width=\"10\"></colgroup><thead><tr><th>"), inl(b, 0), buf_str(b, "<th>"), inl(b, 0), buf_str(b, "</thead><tbody><tr><td>"), blk(b, d + 1), buf_str(b, "<td>"), blk(b, d + 1), buf_str(b, "</tbody></table>"); break;
    case 7: buf_str(b, "<table border=\"0\" cellspacing=\"0\" width=\"100%\"><tr><td>"), blk(b, d + 1), buf_str(b, "</td></tr></table>"); break;
    case 8: buf_str(b, "<table border=\"1\"><tr><td colspan=\"2\">"), blk(b, d + 1), buf_str(b, "</td></tr><tr><td>"), blk(b, d + 1), buf_str(b, "</td><td><table><tr><td>"), blk(b, d + 1), buf_str(b, "</td><td>"), inl(b, 0), buf_str(b, "</td></tr></table></td></tr></table>"); break;
    case 9: buf_str(b, "<pre>\n"), inl(b, 0), buf_str(b, "\n\n   "), inl(b, 0), buf_str(b, "\n</pre>"); break;
    case 10: buf_str(b, "<blockquote style=\"margin:0 0 0 40px;border:none;padding:0px\">"), blk(b, d + 1), buf_str(b, "</blockquote>"); break;
    case 11: buf_str(b, "<dl><dt>"), inl(b, 0), buf_str(b, "<dd>"), blk(b, d + 1), buf_str(b, "</dl>"); break;
    case 12: buf_str(b, "<p class=\"MsoListParagraph\" style=\"margin-left:36.0pt;text-indent:-18.0pt;mso-list:l0 level1 lfo1\"><![if !supportLists]><span><span style=\"mso-list:Ignore\">1.<span>&nbsp; </span></span></span><![endif]>"), inl(b, 0), buf_str(b, "</p>"); break;
    case 13: buf_str(b, "<details><summary>"), inl(b, 0), buf_str(b, "</summary>"), blk(b, d + 1), buf_str(b, "</details>"); break;
    case 14: buf_str(b, "<center>"), blk(b, d + 1), buf_str(b, "</center>"); break;
    case 15: buf_str(b, "<div dir=\"rtl\" style=\"text-align:right\">"), inl(b, 0), buf_str(b, "</div>"); break;
    case 16: buf_str(b, "<h1>"), inl(b, 0), buf_str(b, "</h1>"); break;
    case 17: buf_str(b, "<p>"), inl(b, 0), buf_str(b, "<div>"), inl(b, 0), buf_str(b, "</div></p>"); break;
    case 18: buf_str(b, simple ? "<a><div>" : "<a href=\"https://y.example/\"><div>"), inl(b, 0), buf_str(b, "</div></a>"); break;
    case 19: hid(b); break;
    case 20: buf_str(b, "<div style=\"white-space:pre-line\">"), inl(b, 0), buf_str(b, "\n  "), inl(b, 0), buf_str(b, "</div>"); break;
    case 21: buf_str(b, "<form><fieldset><legend>"), inl(b, 0), buf_str(b, "</legend>"), blk(b, d + 1), buf_str(b, "</fieldset></form>"); break;
    case 22: buf_str(b, "<table><tbody><tr>"); for (int n = 1 + R(4); n; n--) buf_str(b, "<td style=\"border:1px solid\" rowspan=\"2\">"), inl(b, 0), buf_str(b, "</td>"); buf_str(b, "</tr><tr><td>"), inl(b, 0), buf_str(b, "</td></tr></tbody></table>"); break;
    case 23: buf_str(b, "<hr>"); break;
    case 24: buf_str(b, "<div style=\"display:flex\"><div>"), inl(b, 0), buf_str(b, "</div><div>"), blk(b, d + 1), buf_str(b, "</div></div>"); break;
    case 25: buf_str(b, "<table><tr><td>"), inl(b, 0), buf_str(b, "</td></tr><tfoot><tr><td>"), inl(b, 0), buf_str(b, "</td></tr></tfoot></table>"); break;
    default: buf_str(b, "<section><article>"), blk(b, d + 1), buf_str(b, "</article></section>");
    }
}
typedef struct { Vec(char *) v; } Toks;
static void toks(const char *s, Toks *t) { // "w12…~", blanks as one
    for (const char *p = s ? s : ""; *p; p++) {
        if (!((*p == 'w' || *p == 'h' || *p == 'm') && p[1] >= '0' && p[1] <= '9')) continue;
        const char *e = p + 1;
        while (*e && *e != '~' && (u8)*e > ' ' && !strchr("()", *e) && !((*e == 'w' || *e == 'm') && e[1] >= '0' && e[1] <= '9')) e++;
        if (*e != '~') continue;
        Buf b = {0};
        for (const char *q = p, *end = e + 1; q < end;) {
            u32 cp = utf8_next(&q, end);
            if (cp == 0xAD || cp == 0x200B) continue;
            if (cp == 0xA0 || cp == '\n') cp = ' ';
            if (cp == ' ' && b.n && b.p[b.n - 1] == ' ') continue;
            buf_utf8(&b, cp);
        }
        vec_push(&t->v, b.p);
        p = e;
    }
}
static void toks_free(Toks *t) { for (int i = 0; i < t->v.n; i++) free(t->v.v[i]); vec_free(&t->v); }
static int by_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static const char *differ(const Toks *a, const Toks *b, bool order) {
    static char why[300];
    Toks x = {0}, y = {0};
    for (int i = 0; i < a->v.n; i++) vec_push(&x.v, a->v.v[i]);
    for (int i = 0; i < b->v.n; i++) vec_push(&y.v, b->v.v[i]);
    if (!order) { if (x.v.n) qsort(x.v.v, (size_t)x.v.n, sizeof(char *), by_str); if (y.v.n) qsort(y.v.v, (size_t)y.v.n, sizeof(char *), by_str); }
    why[0] = 0;
    for (int i = 0; i < MAX(x.v.n, y.v.n); i++) {
        const char *p = i < x.v.n ? x.v.v[i] : "-", *q = i < y.v.n ? y.v.v[i] : "-";
        if (strcmp(p, q)) { snprintf(why, sizeof why, "at %d of %d/%d: \"%s\" against \"%s\"", i, x.v.n, y.v.n, p, q); break; }
    }
    vec_free(&x.v), vec_free(&y.v);
    return why[0] ? why : NULL;
}
static void seen_by(const char *html_, Buf *out) { // what the reader shows
    char *whole = raw_packed(html_) ? raw_open(html_) : NULL; // the box was lost while it was quoted: as in the reader the letter in it, not its source. It is cleaned before it goes to anybody
    const char *const html = whole ? whole : html_;
    for (int i = 0; i < 5; i++) { // on a busy computer its box may be lost
        Doc *d = doc_html(html, strlen(html), &(DocOptions){.body = ui_type(app.ui, T_READ), .text = 0xFF17202C, .sheet = 0xFFFFFFFF});
        SOON((doc_layout(d, 700, 1), !doc_waits(d))); if (doc_has_quote(d)) doc_toggle_quote(d); SOON((doc_layout(d, 700, 1), !doc_waits(d)));
        for (double end = now_s() + STEADY; now_s() < end; settle(.01)) { // it may say "not yet", and more than once
            out->n = 0; buf_str(out, "");
            doc_plain(d, out);
            if (!doc_waits(d)) break;
        }
        const bool lost = doc_lost(d);
        doc_free(d);
        if (!lost) break;
    }
    free(whole);
}
static void wild_say(u32 seed, const char *step, const char *why, const char *src, Composer *c) {
    if (!why) return;
    failed++;
    if (++wild_wrong > 12) return;
    printf("## seed %u, %s: %s\n", seed, step, why);
    if (getenv("LOG")) { Buf t = {0}; buf_str(&t, ""); editor_text(c->ed, &t); printf("── source\n%s\n── editor\n%s\n── html\n%s\n── text\n%s\n", src, t.p, c->d.html ? c->d.html : "", c->d.text); buf_free(&t); }
}
static void wild_look(u32 seed, const char *step, const Toks *want, const char *src, Composer *c, bool order) {
    letter_collect(c);
    Toks t = {0}, s = {0}, e = {0}; Buf r = {0}, ed = {0};
    buf_str(&ed, ""); editor_text(c->ed, &ed); if (c->quote) editor_text(c->quote, &ed);
    char w[100];
    toks(ed.p, &e); snprintf(w, sizeof w, "%s, editor", step); if (c->quote || c->quote_gone) wild_say(seed, w, differ(want, &e, order), src, c);
    seen_by(c->d.html, &r); toks(r.p, &s); snprintf(w, sizeof w, "%s, HTML part read", step); wild_say(seed, w, differ(want, &s, order), src, c);
    Buf cl = {0}; for (const char *l = c->d.text; *l; l++) if (*l == '\n') { buf_ch(&cl, ' '); while (l[1] == '>' || (l[1] == ' ')) l++; } else buf_ch(&cl, *l); buf_str(&cl, "");
    toks(cl.p, &t); snprintf(w, sizeof w, "%s, text part", step); wild_say(seed, w, differ(want, &t, order), src, c);
    toks_free(&t), toks_free(&s), toks_free(&e), buf_free(&r), buf_free(&ed), buf_free(&cl);
}
static void wild_wild(Editor *e, u32 seed) { // some edits, as a hand makes them
    static const char *const IN[] = {"m%d~", " m%dა~ ", "m%dש~\n", "- m%d~\n", "**m%d~** ", "# m%d~", "> m%d~", "\tm%d~"};
    for (int k = 0; k < 12; k++) {
        Buf t = {0}; buf_str(&t, ""); editor_text(e, &t);
        int n = (int)t.n, a = n ? R(n + 1) : 0, b = R(3) ? a : MIN(n, a + R(60));
        while (a < n && ((u8)t.p[a] & 0xC0) == 0x80) a++;
        while (b < n && ((u8)t.p[b] & 0xC0) == 0x80) b++;
        editor_select(e, a, b);
        char w[60]; snprintf(w, sizeof w, IN[R(COUNT(IN))], 1000 + ++wild_no);
        switch (R(22)) {
        case 0: case 1: case 2: cmd_type(e, w, (int)strlen(w)); break;
        case 3: cmd_enter(e, R(2)); break;
        case 4: cmd_backspace(e, R(2)); break;
        case 5: cmd_delete(e, R(2)); break;
        case 6: cmd_tab(e, R(2)); break;
        case 7: editor_toggle(e, (u32[]){1, 2, 4, 16}[R(4)]); break;
        case 8: editor_set_para(e, (ParaKind[]){P_BODY, P_H1, P_H2, P_BULLET, P_NUMBER, P_QUOTE, P_CODE}[R(7)]); break;
        case 9: editor_indent(e, R(2) ? 1 : -1); break;
        case 10: editor_align(e, R(3) - 1); break;
        case 11: editor_clear_format(e); break;
        case 12: editor_insert_table(e, 1 + R(3), 1 + R(3)); break;
        case 13: editor_insert_rule(e); break;
        case 14: editor_undo(e); break;
        case 15: editor_redo(e); break;
        case 16: cmd_table(e, (int[]){TB_ROW_ABOVE, TB_ROW_BELOW, TB_COL_LEFT, TB_COL_RIGHT, TB_DEL_ROW, TB_DEL_COL, TB_DEL}[R(7)]); break;
        case 17: editor_select(e, a, a); break;
        case 18: { Buf h = {0}, w2 = {0}; editor_selected_html(e, &h); buf_str(&h, ""); a = R(n + 1); while (a < n && ((u8)t.p[a] & 0xC0) == 0x80) a++; editor_select(e, a, a); editor_insert_html(e, h.p, (int)h.n); buf_free(&h), buf_free(&w2); break; }
        case 19: editor_set_color(e, 0xFFFFFFFF, 1); break;
        case 20: { Buf p = {0}; buf_str(&p, ""); blk(&p, 2); editor_insert_html(e, p.p, (int)p.n); buf_free(&p); break; }
        default: editor_insert_text(e, w, -1);
        }
        const char *bad = editor_broken(e);
        if (bad) { failed++; printf("## seed %u: broken: %s\n", seed, bad); buf_free(&t); return; }
        buf_free(&t);
    }
}
static void wild_drafts(void) {
    const int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 12;
    const u32 from = getenv("SEED") ? (u32)atoi(getenv("SEED")) : 1;
    win = app.win;
    for (int r = 0; r < rounds; r++) {
        const u32 seed = from + (u32)r; toss = seed * 7919u + 77; wild_no = 0; simple = seed & 1;
        Buf src = {0}, r0 = {0};
        blk(&src, 0); buf_str(&src, "<div>w0~</div>");
        Toks want = {0};
        seen_by(src.p, &r0); toks(r0.p, &want);
        for (int i = 0; i < want.v.n; i++) if (*want.v.v[i] == 'h') { printf("## seed %u: the reader shows a hidden word\n", seed); break; }
        Draft d = {.account = account_at(0)->id, .html = xstrdup(src.p), .subject = xstrdup("x"), .draft_email = 1};
        Composer *c = compose_open(&d); settle(.005); SOON(!editor_late(c->ed));
        wild_look(seed, "as it came", &want, src.p, c, true);
        editor_select(c->ed, 0, 0); editor_insert_text(c->ed, "m1~ ", -1);
        Toks w2 = {0}; vec_push(&w2.v, xstrdup("m1~")); for (int i = 0; i < want.v.n; i++) vec_push(&w2.v, xstrdup(want.v.v[i])); toks_free(&want); want = w2;
        wild_look(seed, "written into", &want, src.p, c, true);
        if (!simple) { compose_leave(c, false); settle(.002); toks_free(&want), buf_free(&src), buf_free(&r0); continue; }
        wild_wild(c->ed, seed); SOON(!editor_part_coming(c->ed));
        Buf t = {0}; buf_str(&t, ""); editor_text(c->ed, &t); toks_free(&want); toks(t.p, &want); buf_free(&t);
        wild_look(seed, "edited", &want, src.p, c, true);
        c = again(c); wild_look(seed, "edited, opened again", &want, src.p, c, true);
        editor_select(c->ed, 0, 0); editor_insert_text(c->ed, " ", 1);
        wild_look(seed, "edited, opened again, touched", &want, src.p, c, true);
        letter_plain(c, true); settle(.002); letter_collect(c);
        { Toks p = {0}; Buf e = {0}; buf_str(&e, ""); editor_text(c->ed, &e); toks(e.p, &p); if (!c->quote_gone) toks(c->quote_raw, &p); wild_say(seed, "plain", differ(&want, &p, true), src.p, c); toks_free(&p), buf_free(&e); }
        compose_leave(c, false); settle(.002);
        toks_free(&want), buf_free(&src), buf_free(&r0);
    }
}
static void wild_quotes(void) { // the letters of others, answered and passed on: every word that the reader shows, and no other
    const int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 8;
    const u32 from = getenv("SEED") ? (u32)atoi(getenv("SEED")) : 1;
    win = app.win; wild_wrong = 0;
    for (int r = 0; r < rounds; r++) {
        const u32 seed = from + (u32)r; toss = seed * 7919u + 99; wild_no = 0; simple = seed & 1;
        Buf src = {0}, raw = {0}, r0 = {0};
        buf_str(&src, "<html xmlns:o=\"urn:schemas-microsoft-com:office:office\"><head><meta charset=\"utf-8\"><style>p.MsoNormal{margin:0} .x{color:red}</style></head><body>"); blk(&src, 0); buf_str(&src, "<div>w0~</div></body></html>");
        static int no; buf_fmt(&raw, "From: Ana <ana@far.example>\r\nTo: mariam@kobalia.example\r\nSubject: s%d\r\nMessage-ID: <q%d@far.example>\r\nDate: Mon, 04 May 2026 10:00:00 +0000\r\nMIME-Version: 1.0\r\nContent-Type: text/html; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n%s\r\n", no, no, src.p); no++;
        const int id = brought(raw.p, ROLE_INBOX);
        Toks want = {0};
        const Email *e = email_get(id);
        SOON(e->body == BODY_READY);
        seen_by(e->html, &r0); toks(r0.p, &want);
        for (int way = 0; way < 3; way++) {
            Draft d = {0};
            if (way < 2) draft_reply(id, false, NULL, &d); else draft_forward(id, false, &d);
            Composer *c = compose_open(&d); settle(.005); SOON(!editor_late(c->ed) && !c->quote_busy);
            if (way == 1) letter_unfold(c);
            if (way) SOON(!editor_late(c->quote)); // until then it takes no typing
            if (way) wild_look(seed, way == 1 ? "answered" : "passed on", &want, src.p, c, true);
            else { letter_collect(c); wild_look(seed, "answered, folded", &want, src.p, c, true); }
            if (way) {
                Buf t = {0}; buf_str(&t, ""); editor_text(c->quote, &t);
                editor_select(c->quote, (int)t.n, (int)t.n); editor_insert_text(c->quote, " m1~", -1); buf_free(&t);
                Toks w2 = {0}; for (int i = 0; i < want.v.n; i++) vec_push(&w2.v, xstrdup(want.v.v[i])); vec_push(&w2.v, xstrdup("m1~"));
                wild_look(seed, "and written into", &w2, src.p, c, true);
                letter_plain(c, true); letter_collect(c);
                { Toks p = {0}; Buf cl = {0}; for (const char *l = c->d.text; *l; l++) if (*l == '\n') { buf_ch(&cl, ' '); while (l[1] == '>' || l[1] == ' ') l++; } else buf_ch(&cl, *l); buf_str(&cl, ""); toks(cl.p, &p); wild_say(seed, "in plain text", differ(&w2, &p, true), src.p, c); toks_free(&p), buf_free(&cl); }
                toks_free(&w2);
            }
            compose_leave(c, false); settle(.002);
        }
        toks_free(&want), buf_free(&src), buf_free(&raw), buf_free(&r0);
    }
}
typedef struct { char *words, *to, *cc, *bcc, *from, *files, *subject, *sealed; bool plain, sign, encrypt, quote_gone; } Sheet;
static void sheet_free(Sheet *s) { free(s->words), free(s->to), free(s->cc), free(s->bcc), free(s->from), free(s->files), free(s->subject), free(s->sealed); *s = (Sheet){0}; }
static char *mails(const Addrs *a) { Buf b = {0}; buf_str(&b, ""); for (int i = 0; i < a->n; i++) buf_fmt(&b, "%s ", a->v[i].email); return b.p; }
static char *squeezed_(const char *s) { Buf b = {0}; buf_str(&b, ""); for (; s && *s; s++) if ((u8)*s > ' ' && *s != '>') buf_ch(&b, *s); return b.p; }
static void sheet_now(Composer *c, Sheet *s) {
    sheet_free(s);
    Buf t = {0}; buf_str(&t, ""); editor_text(c->ed, &t); if (!editor_empty(c->sig)) editor_text(c->sig, &t);
    s->words = squeezed_(t.p); buf_free(&t);
    s->to = mails(&c->d.to), s->cc = mails(&c->d.cc), s->bcc = mails(&c->d.bcc);
    s->from = xstrdup(letter_nobody(c) ? "nobody" : letter_identity(c)->email);
    Buf f = {0}; buf_str(&f, ""); for (int i = 0; i < c->d.files.n; i++) buf_fmt(&f, "%s ", c->d.files.v[i].name); s->files = f.p;
    s->subject = xstrdup(c->subject.p ? c->subject.p : ""); s->plain = c->d.plain, s->sign = c->d.sign, s->encrypt = c->d.encrypt;
    s->sealed = c->d.sealed ? xstrdup(c->d.sealed) : NULL;
}
static char *xasprintf_(const char *f, const char *a) { char *p = NULL; if (asprintf(&p, f, a) < 0) exit(3); return p; }
static void test_stories(void) {
    const int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 12;
    const u32 from = getenv("SEED") ? (u32)atoi(getenv("SEED")) : 1;
    char err[CRYPT_ERR], file[3][140]; KeyInfo k;
    for (int i = 0; i < 3; i++) { snprintf(file[i], sizeof file[i], "%s/f%d.txt", dir, i); char w[40]; snprintf(w, sizeof w, "content of file %d", i); write_file(file[i], w, strlen(w), 0600); }
    static const char *const WHO[] = {"zaza@example.org", "nino@example.org", "ana@far.example", "lela@example.org"};
    for (int i = 0; i < 4; i++) if (i != 2 && !pgp_find(WHO[i], &k)) CHECK(pgp_generate("K", WHO[i], "", err));
    Account *a = account_at(0); const int home = a->id;
    while (account_get(home)->identities.n < 2) { Identity made = {.name = "Shop", .email = "mariam+shop@kobalia.example", .signature_html = "<div>Shop</div>"}; account_save_identity(home, &made); settle(1.2); }
    for (int i = 0; i < account_get(home)->identities.n; i++) if (!pgp_find(account_get(home)->identities.v[i].email, &k)) CHECK(pgp_generate("Me", account_get(home)->identities.v[i].email, "", err));
    int wrong_ = 0; const double undo = cfg.undo_send; cfg.undo_send = 30;
    for (int r = 0; r < rounds; r++) {
        const u32 seed = from + (u32)r; toss = seed * 7919u + 3; int word = 0;
        const bool log = getenv("LOG") != NULL;
        char subject[40]; snprintf(subject, sizeof subject, "Story %u", seed);
        Composer *c = fresh(); buf_str(&c->subject, subject); field_paste(c, FL_TO, WHO[R(4)]);
        editor_insert_text(c->ed, "w0~ ", -1);
        const int num = c->num; Sheet s = {0}; bool gone = false;
        for (int step = 0; step < 60 && !gone; step++) {
            c = compose_by_num(num);
            if (!c) { gone = true; break; }
            const int what = step > 45 ? 12 : R(20);
            char w[40]; snprintf(w, sizeof w, "w%d~ ", ++word);
            if (log) printf("  %u.%d: %d (sends %d sealing %d waits %d checking %d asks %d sent_at %d) %s\n", seed, step, what, c->sends, c->sealing, c->wait_files, c->checking, c->seal_ask, c->sent_at > 0, c->seal_ask ? c->seal_error : c->checking && c->problems.n ? c->problems.v[0].title : "");
            if (c->checking || c->seal_ask) { // the person reads it
                bool stops = c->seal_ask; for (int i = 0; i < c->problems.n; i++) stops |= c->problems.v[i].stops;
                if (c->seal_ask || stops || R(3)) { c->checking = c->seal_ask = false; if (stops && c->d.encrypt) encrypt_set(c, false); if (stops && c->d.sign && R(2)) c->d.sign = false; }
                else { settle(.02); if (compose_by_num(num) == c && c->checking) c->sent_press = 0, key(KEY_ENTER, MOD_CTRL, NULL); }
                continue;
            }
            switch (what) {
            case 0: case 1: case 2: { Buf t = {0}; buf_str(&t, ""); editor_text(c->ed, &t); const char *sp = strchr(t.p, '~'); int at = R(2) && sp ? (int)(sp - t.p) + 1 : (int)t.n; editor_select(c->ed, at, at); editor_insert_text(c->ed, w, -1); buf_free(&t); break; }
            case 3: field_paste(c, R(FL_REPLY), WHO[R(4)]); break;
            case 4: { Addrs *x = field_addrs(c, R(FL_REPLY)); if (x->n && recipients(c) > 1) addr_remove(x, R(x->n)); break; }
            case 5: c->d.sign = !c->d.sign; compose_touch(c); break;
            case 6: encrypt_set(c, !c->d.encrypt); break;
            case 7: letter_plain(c, !c->d.plain); break;
            case 8: file_add_path(c, file[R(3)], false); break;
            case 9: if (c->d.files.n) file_remove(c, R(c->d.files.n)); break;
            case 10: { const Account *h = account_get(home); compose_sender(c, home, h->identities.v[R(h->identities.n)].id); break; }
            case 11: editor_select(c->ed, 0, R(6)); editor_replace_selection(c->ed, w); break;
            default: if (step > 45 && c->sends) break; // pressed while it waits it is taken back
                send_try(c, 0); c->sent_press = 0; // some time has passed
            }
            compose_redraw(c);
            sheet_now(c, &s);
            for (int i = R(5) ? R(30) : 200; i > 0; i--) { loop_step(.002); c = compose_by_num(num); if (!c) { gone = true; break; } if (i % 40 == 7) compose_redraw(c); sheet_now(c, &s); }
        }
        for (double end = now_s() + STEADY; !gone && (c = compose_by_num(num)) && c->sends && now_s() < end; loop_step(.002)) sheet_now(c, &s); // it is on its way
        gone |= !compose_by_num(num);
        const Email *e = NULL; int box = 0, n = 0;
        for (int i = 0; i < outbox_count(); i++) if (str_eq(outbox_at(i).subject, subject)) box = outbox_at(i).id, e = email_get(outbox_at(i).email), n++;
        const char *why = NULL; char *got = NULL, *want = NULL; Draft d = {0};
        if (!gone) why = "it never went", printf("  sends %d waits %d sealing %d sign %d enc %d\n", c->sends, c->wait_files, c->sealing, c->d.sign, c->d.encrypt);
        else if (n != 1) why = n ? "twice in the outbox" : "not in the outbox";
        else {
            SOON(e->body == BODY_READY);
            #define EQ(name, a_, b_) do { char *x_ = (a_), *y_ = (b_); if (!why && !str_eq(x_, y_)) why = name, got = xstrdup(x_), want = xstrdup(y_); free(x_), free(y_); } while (0)
            Addrs me = {0}; if (e->from.n) addr_add(&me, NULL, e->from.v[0].email);
            EQ("sender", mails(&me), xasprintf_("%s ", s.from)); addrs_free(&me);
            EQ("To", mails(&e->to), xstrdup(s.to)); EQ("Cc", mails(&e->cc), xstrdup(s.cc)); EQ("Bcc", mails(&e->bcc), xstrdup(s.bcc));
            Buf t = {0}; buf_str(&t, ""); if (e->html) seen_by(e->html, &t); else buf_str(&t, e->text ? e->text : "");
            EQ("words", squeezed_(t.p), s.plain ? squeezed_(e->text) : xstrdup(s.words));
            char *all = squeezed_(t.p); for (char *p = s.words, *q; *p; p = q) { q = strchr(p, '~'); if (!q) break; q++; char *one = xstrndup(p, (size_t)(q - p)); if (!why && !strstr(all, one)) why = "a word is missing", got = xstrdup(all), want = xstrdup(one); free(one); } free(all); buf_free(&t);
            if (!mail_unsend(box, &d)) why = why ? why : "cannot be taken back";
            else {
                Buf f = {0}; buf_str(&f, ""); for (int i = 0; i < d.files.n; i++) buf_fmt(&f, "%s ", d.files.v[i].name);
                EQ("files", f.p, xstrdup(s.files));
                if (!why && (d.sign != s.sign || d.encrypt != s.encrypt || d.plain != s.plain)) why = "sign, encrypt or plain";
            }
            if (!why && (s.sign || s.encrypt)) {
                if (!s.sealed) why = "not sealed";
                else {
                    char *in = s.encrypt ? opened(s.sealed) : xstrdup(s.sealed); Mime *m = NULL; Email *x = NULL;
                    if (s.encrypt != (strstr(s.sealed, "multipart/encrypted") != NULL)) why = "sealed otherwise";
                    m = mime_foreign(in, strlen(in), &x);
                    char *tx = squeezed_(x && x->text ? x->text : ""); if (s.sign && !s.encrypt && !strstr(s.sealed, "multipart/signed")) why = "not signed";
                    for (char *p = s.words, *q; !why && *p; p = q) { q = strchr(p, '~'); if (!q) break; q++; char *one = xstrndup(p, (size_t)(q - p)); if (!strstr(tx, one)) why = "a word is missing in the sealed one", got = xstrdup(tx), want = xstrdup(one); free(one); }
                    Email *head = NULL; Mime *hm = mime_foreign(s.sealed, strlen(s.sealed), &head);
                    if (head && !str_starts(s.sealed, "Fosta-Parts")) { EQ("sealed From", mails(&head->from), xasprintf_("%s ", s.from)); EQ("sealed To", mails(&head->to), xstrdup(s.to)); EQ("sealed Cc", mails(&head->cc), xstrdup(s.cc)); }
                    if (hm) mime_free(hm);
                    if (head) email_free(head);
                    for (int i = 0; !why && i < d.files.n; i++) if (!strstr(in, d.files.v[i].name)) why = "a file is missing in the sealed one";
                    if (m) mime_free(m);
                    if (x) email_free(x);
                    free(in), free(tx);
                }
            }
        }
        if (why) { failed++; if (++wrong_ < 10) printf("## story %u: %s\n   got  %.300s\n   want %.300s\n", seed, why, got ? got : "", want ? want : ""); }
        free(got), free(want), draft_free(&d), sheet_free(&s);
        put_away();
    }
    cfg.undo_send = undo;
}
static void test_wild(void) {
    Buf p = {0}, r = {0}; raw_pack("<p>w1&lt;b&gt;~ w2&ccaron;~</p>", &p); // as it stands in a letter whose quotation nobody could clean yet
    seen_by(p.p, &r); CHECK(strstr(r.p, "w1<b>~ w2č~")); buf_free(&p), buf_free(&r);
    wild_drafts(), wild_quotes();
}
