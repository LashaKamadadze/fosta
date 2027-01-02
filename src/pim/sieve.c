// Rules as a Sieve script (RFC 5228, with 3894, 5173, 5232, 5429, 5490, 9042), and
// the same rules applied here. What one says, the other must say.
#include "pim/letters.h"
#include "pim/mime_code.h"

// ── Values ──────────────────────────────────────────────────────
// Sieve folds only a to z. Other letters are looked for as written, small, with
// a capital first, and in capitals: the ways in which words occur.
static int variants(const char *value, char *out[4]) {
    int n = 0;
    bool ascii = true;
    for (const char *s = value; *s; s++) ascii &= (u8)*s < 0x80;
    for (int way = 0; way < (ascii ? 1 : 4); way++) {
        Buf b = {0};
        buf_add(&b, "", 0);
        bool first = true;
        for (const char *s = value, *end = s + strlen(s); s < end;) {
            u32 c = utf8_next(&s, end), low = letter_lower(c);
            if (c < 0x20 || c == 0x7F) c = low = ' ';
            buf_utf8(&b, way == 0 ? c : way == 1 ? low : way == 3 || first ? letter_upper(low) : low);
            first = !cp_is_word(c);
        }
        bool twice = false;
        for (int i = 0; i < n; i++) twice |= str_ieq(out[i], b.p); // a to z do not count
        if (twice) buf_free(&b);
        else out[n++] = b.p;
    }
    return n;
}
static char *trimmed(const char *s) {
    s = s ? s : "";
    while (cp_is_space((u8)*s) && (u8)*s < 0x80) s++;
    size_t n = strlen(s);
    while (n && (u8)s[n - 1] <= 32) n--;
    return xstrndup(s, n);
}
static u64 size_of(const char *s) { // 5 MB, 500k, 1.5 G; a number alone means bytes
    double v = 0, unit = 1;
    int digits = 0;
    while (s && *s == ' ') s++;
    for (; s && ((*s >= '0' && *s <= '9') || *s == ' '); s++) if (*s != ' ') { v = v * 10 + *s - '0'; digits++; }
    if (s && (*s == '.' || *s == ',')) for (double f = .1; *++s >= '0' && *s <= '9'; f /= 10) v += f * (*s - '0');
    while (s && *s == ' ') s++;
    if (s && digits) unit = (*s | 32) == 'k' ? 1e3 : (*s | 32) == 'm' ? 1e6 : (*s | 32) == 'g' ? 1e9 : 1;
    v *= unit;
    return v > 2147483647 ? 2147483647 : (u64)v; // servers keep it in 32 bits
}
static bool header_ok(const char *s) {
    if (!s || !*s || strlen(s) > 200) return false;
    for (; *s; s++) if ((u8)*s <= 32 || (u8)*s >= 127 || *s == ':') return false;
    return true;
}
static bool usable(const RuleIf *f) { // a condition without a value is never true
    if (f->field == RF_ATTACH) return true;
    if (f->field == RF_HEADER && !header_ok(f->header)) return false;
    if (f->op == RO_EXISTS) return true;
    if (f->field == RF_SIZE) return size_of(f->value) > 0;
    for (const char *s = f->value; s && *s; s++) if ((u8)*s > 32) return true;
    return false;
}

// ── Writing ─────────────────────────────────────────────────────
enum { NEED_FILEINTO = 1, NEED_COPY = 2, NEED_FLAGS = 4, NEED_BODY = 8, NEED_REJECT = 16, NEED_MAILBOX = 32, NEED_SPECIAL = 64, NEED_ID = 128 };
static void quote(Buf *b, const char *s) {
    buf_ch(b, '"');
    for (; s && *s; s++) {
        if (*s == '"' || *s == '\\') buf_ch(b, '\\');
        buf_ch(b, (u8)*s < 32 ? ' ' : *s);
    }
    buf_ch(b, '"');
}
static void key(Buf *b, const char *before, const char *s, const char *after, bool pattern) { // in a pattern * and ? must be meant literally
    Buf t = {0};
    buf_str(&t, before);
    for (; *s; s++) { if (pattern && strchr("*?\\", *s)) buf_ch(&t, '\\'); buf_ch(&t, *s); }
    buf_str(&t, after);
    quote(b, t.p);
    buf_free(&t);
}
static void keys(Buf *b, const char *value, RuleOp op, bool person, bool many) { // person: a name, before the address in <>; many: also of the second one and later
    char *v[4];
    int n = variants(value, v), count = 0;
    bool pattern = op == RO_STARTS || op == RO_ENDS || person;
    if (n > 1 || person) buf_ch(b, '[');
    for (int i = 0; i < n; i++) {
        for (int q = 0; q < (person ? many && op != RO_ENDS ? 4 : 2 : 1); q++) { // Nino <…>, "Nino" <…>, and both after a comma
            static const char *const marks[] = {"", "\"", "*, ", "*, \""};
            const char *before = op == RO_ENDS ? "*" : person ? marks[q] : "", *after = op == RO_STARTS ? "*" : person ? q % 2 ? "\" <*" : " <*" : "";
            if (count++) buf_str(b, ", ");
            key(b, before, v[i], after, pattern);
        }
        free(v[i]);
    }
    if (n > 1 || person) buf_ch(b, ']');
}
static const char *match_of(RuleOp op) { return op == RO_IS ? ":is" : op == RO_STARTS || op == RO_ENDS ? ":matches" : ":contains"; }
static void test(Buf *b, const RuleIf *f, int *need) {
    if (!usable(f)) { buf_str(b, "false"); return; }
    char *v = trimmed(f->value);
    if (f->op == RO_NOT_CONTAINS && f->field != RF_SIZE && f->field != RF_ATTACH) buf_str(b, "not ");
    RuleOp op = f->op;
    switch (f->field) {
    case RF_FROM: case RF_TO: {
        const char *names = f->field == RF_FROM ? "\"from\"" : "[\"to\", \"cc\"]";
        if (op == RO_EXISTS) buf_fmt(b, "%s %s", f->field == RF_FROM ? "exists" : "header :matches", names);
        if (op == RO_EXISTS && f->field == RF_TO) buf_str(b, " \"*\"");
        if (op == RO_EXISTS) break;
        if (op == RO_CONTAINS || op == RO_NOT_CONTAINS || op == RO_OVER || op == RO_UNDER) { buf_fmt(b, "header :contains %s ", names); keys(b, v, RO_CONTAINS, false, false); break; }
        bool person = !strchr(v, '@'); // then it may be the name as well
        if (person) buf_str(b, "anyof(");
        buf_fmt(b, "address :all %s %s ", match_of(op), names);
        keys(b, v, op, false, false);
        if (person) { buf_fmt(b, ", header :matches %s ", names); keys(b, v, op, true, f->field == RF_TO); buf_ch(b, ')'); }
        break;
    }
    case RF_SUBJECT: case RF_LIST: case RF_HEADER: {
        const char *name = f->field == RF_SUBJECT ? "subject" : f->field == RF_LIST ? "list-id" : f->header;
        if (op == RO_EXISTS && f->field == RF_SUBJECT) { buf_str(b, "header :matches \"subject\" \"?*\""); break; } // an empty one is none
        if (op == RO_EXISTS) { buf_str(b, "exists "); quote(b, name); break; }
        buf_fmt(b, "header %s ", match_of(op));
        quote(b, name);
        buf_ch(b, ' ');
        keys(b, v, op, false, false);
        break;
    }
    case RF_BODY:
        *need |= NEED_BODY;
        if (op == RO_EXISTS) { buf_str(b, "body :text :matches \"?*\""); break; }
        buf_fmt(b, "body :text %s ", match_of(op));
        keys(b, v, op, false, false);
        break;
    case RF_SIZE: buf_fmt(b, "size %s %llu", op == RO_UNDER ? ":under" : ":over", (unsigned long long)size_of(v)); break;
    case RF_ATTACH: // Sieve cannot ask for attachments as such; this is how letters with them are built
        if (op == RO_NOT_CONTAINS) buf_str(b, "not ");
        buf_str(b, "header :matches \"content-type\" [\"multipart/mixed*\", \"application/*\", \"image/*\", \"audio/*\", \"video/*\"]");
        break;
    }
    free(v);
}
static void file_into(Buf *b, const char *path, const char *id, const char *role, bool copy, int *need) {
    *need |= NEED_FILEINTO | (copy ? NEED_COPY : 0);
    buf_fmt(b, "    fileinto%s ", copy ? " :copy" : "");
    if (path && *path && id && *id) { *need |= NEED_ID; buf_str(b, ":mailboxid "); quote(b, id); buf_ch(b, ' '); } // that one, whatever it is called; the path is for when it is gone
    if (path && *path) { *need |= NEED_MAILBOX; buf_str(b, ":create "); quote(b, path); }
    else { *need |= NEED_SPECIAL; buf_fmt(b, ":specialuse \"\\\\%s\" \"%s\"", role, role); } // the server knows which one it is
    buf_str(b, ";\n");
}
static void actions(Buf *b, const Rule *r, const char *(*box_path)(int), const char *(*box_id)(int), const char *(*keyword)(int), int *need) {
    // Flags first: they go onto the letter when it is put away
    size_t before = b->n;
    int last = r->thens.n;
    for (int i = 0; i < r->thens.n; i++) if (r->thens.v[i].action == RA_STOP) { last = i; break; }
    for (int i = 0; i < last; i++) {
        const RuleThen *t = &r->thens.v[i];
        const char *flag = t->action == RA_READ ? "\\Seen" : t->action == RA_STAR ? "\\Flagged" : t->action == RA_JUNK ? "$Junk"
                         : t->action == RA_LABEL && keyword ? keyword(t->label) : NULL;
        if (!flag || !*flag) continue;
        *need |= NEED_FLAGS;
        buf_str(b, "    addflag ");
        quote(b, flag);
        buf_str(b, ";\n");
    }
    for (int i = 0; i < last; i++) {
        const RuleThen *t = &r->thens.v[i];
        const char *path = t->box && box_path ? box_path(t->box) : t->there, *id = t->box && box_id ? box_id(t->box) : NULL;
        char *v = trimmed(t->value);
        switch (t->action) {
        case RA_MOVE: case RA_COPY:
            if (path && *path) file_into(b, path, id, NULL, t->action == RA_COPY, need);
            else buf_str(b, "    # The mailbox of this rule no longer exists\n");
            break;
        case RA_TRASH: file_into(b, path, id, "Trash", false, need); break;
        case RA_JUNK: file_into(b, path, id, "Junk", false, need); break;
        case RA_FORWARD:
            if (!strchr(v, '@')) break;
            *need |= NEED_COPY;
            buf_str(b, "    redirect :copy ");
            quote(b, v);
            buf_str(b, ";\n");
            break;
        case RA_REJECT:
            *need |= NEED_REJECT;
            buf_str(b, "    reject ");
            quote(b, *v ? v : "This message was not accepted.");
            buf_str(b, ";\n    stop;\n"); // nothing may follow a refusal
            break;
        case RA_LABEL: case RA_READ: case RA_STAR: case RA_STOP: break;
        }
        free(v);
        if (t->action == RA_REJECT) return;
    }
    if (last < r->thens.n) buf_str(b, "    stop;\n");
    if (b->n == before) buf_str(b, "    keep;\n");
}
void sieve_write(const Rule *const *r, int n, const char *(*box_path)(int box), const char *(*box_id)(int box), const char *(*keyword)(int label), Buf *out) {
    static const struct { int need; const char *name; } names[] = {{NEED_FILEINTO, "fileinto"}, {NEED_MAILBOX, "mailbox"}, {NEED_ID, "mailboxid"}, {NEED_SPECIAL, "special-use"}, {NEED_COPY, "copy"},
        {NEED_FLAGS, "imap4flags"}, {NEED_BODY, "body"}, {NEED_REJECT, "reject"}};
    Buf b = {0};
    int need = 0, count = 0;
    for (int i = 0; i < n; i++) {
        if (!r[i]->on || !r[i]->thens.n) continue;
        count++;
        buf_str(&b, "\n# ");
        mime_clean(r[i]->name && *r[i]->name ? r[i]->name : "Rule without a name", &b); // one line, whatever it holds
        buf_ch(&b, '\n');
        int tests = r[i]->ifs.n;
        buf_str(&b, "if ");
        if (!tests) buf_str(&b, "true");
        else if (tests > 1) buf_str(&b, r[i]->any ? "anyof(\n    " : "allof(\n    ");
        for (int k = 0; k < tests; k++) {
            if (k) buf_str(&b, ",\n    ");
            test(&b, &r[i]->ifs.v[k], &need);
        }
        buf_str(&b, tests > 1 ? ") {\n" : " {\n");
        actions(&b, r[i], box_path, box_id, keyword, &need);
        buf_str(&b, "}\n");
    }
    buf_str(out, "# Written by " APP_NAME " from your rules. Changes made here are lost\n# the next time you change a rule there.\n");
    int k = 0;
    for (int i = 0; i < COUNT(names); i++) if (need & names[i].need) buf_fmt(out, "%s\"%s\"", k++ ? ", " : "require [", names[i].name);
    if (k) buf_str(out, "];\n");
    if (count) buf_add(out, b.p, b.n);
    buf_free(&b);
}

// ── The same, here ──────────────────────────────────────────────
static bool fits(const char *text, const char *v, RuleOp op) { // folds a to z, like the server
    size_t n = strlen(text), k = strlen(v);
    if (op == RO_IS) return str_ieq(text, v);
    if (op == RO_STARTS) return str_istarts(text, v);
    if (op == RO_ENDS) return n >= k && str_ieq(text + n - k, v);
    return strcasestr(text, v) != NULL;
}
static bool any_fits(const char *text, const char *value, RuleOp op) {
    char *v[4];
    int n = variants(value, v);
    bool ok = false;
    for (int i = 0; i < n; i++) { ok |= text && fits(text, v[i], op); free(v[i]); }
    return ok;
}
static bool people_fit(const Addrs *a, const char *v, RuleOp op, bool many) {
    bool person = !strchr(v, '@'), ok = false;
    for (int i = 0; i < a->n && !ok; i++) {
        const char *name = a->v[i].name ? a->v[i].name : "", *mail = a->v[i].email ? a->v[i].email : "";
        if (op == RO_IS || op == RO_STARTS || op == RO_ENDS) {
            ok = any_fits(mail, v, op) || (person && *name && any_fits(name, v, op));
            // Beridze, Nino: in a list the script cannot tell her from two people
            for (const char *c = many && person && op == RO_STARTS ? strstr(name, ", ") : NULL; c && !ok; c = strstr(c + 2, ", ")) ok = any_fits(c + 2, v, op);
        } else {
            Buf b = {0};
            buf_fmt(&b, *name ? "%s <%s>" : "%s%s", name, mail);
            ok = any_fits(b.p, v, RO_CONTAINS);
            buf_free(&b);
        }
    }
    return ok;
}
static char *plain_header(const Email *e, const char *name) { return e->headers ? mime_header(e->headers, name, true) : NULL; }
static bool body_fits(const Email *e, const char *v, RuleOp op) {
    if (e->text && any_fits(e->text, v, op)) return true;
    if (!e->html) return false;
    Buf t = {0};
    html_words(e->html, strlen(e->html), &t);
    bool ok = any_fits(t.p, v, op);
    buf_free(&t);
    return ok;
}
static bool condition(const RuleIf *f, const Email *e) {
    if (!usable(f)) return false;
    char *v = trimmed(f->value), *h = NULL;
    RuleOp op = f->op == RO_NOT_CONTAINS || f->op == RO_OVER || f->op == RO_UNDER ? RO_CONTAINS : f->op;
    bool ok = false, not = f->op == RO_NOT_CONTAINS;
    switch (f->field) {
    case RF_FROM: ok = op == RO_EXISTS ? e->from.n > 0 : people_fit(&e->from, v, op, false); break;
    case RF_TO: ok = op == RO_EXISTS ? e->to.n + e->cc.n > 0 : people_fit(&e->to, v, op, true) || people_fit(&e->cc, v, op, true); break;
    case RF_SUBJECT: ok = op == RO_EXISTS ? e->subject && *e->subject : any_fits(e->subject ? e->subject : "", v, op); break;
    case RF_LIST:
        h = e->list_id ? xstrdup(e->list_id) : plain_header(e, "List-Id");
        ok = h && (op == RO_EXISTS || any_fits(h, v, op));
        break;
    case RF_HEADER: h = plain_header(e, f->header); ok = h && (op == RO_EXISTS || any_fits(h, v, op)); break;
    case RF_BODY:
        // Before the letter is loaded its first words are all there is to go by
        if (op == RO_EXISTS) ok = (e->text && *e->text) || (e->html && *e->html) || (e->preview && *e->preview);
        else ok = e->text || e->html ? body_fits(e, v, op) : e->preview && op != RO_ENDS && any_fits(e->preview, v, op);
        break;
    case RF_SIZE: ok = f->op == RO_UNDER ? e->size < size_of(v) : e->size > size_of(v); not = false; break;
    case RF_ATTACH: ok = (e->flags & F_ATTACH) != 0; break;
    }
    free(v);
    free(h);
    return ok != not;
}
bool rule_matches(const Rule *r, const Email *e) {
    if (!r->ifs.n) return true;
    for (int i = 0; i < r->ifs.n; i++) if (condition(&r->ifs.v[i], e) == r->any) return r->any;
    return !r->any;
}
