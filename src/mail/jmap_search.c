// The search language of mail.h as a filter for the server (RFC 8621, 4.4.1).
// Same grammar as search.c, which answers from what is here already. Where the server cannot be asked just that, it is asked for more, and lists.c looks at what comes. Under a
// "not" more is less: there such a condition holds for no letter (NEVER), and all of them pass
#include "mail/jmap.h"
#include <ctype.h>

typedef struct { const char *p, *end; int depth, account; bool hidden, negated; } Parse; // hidden: asks for trash or spam itself; negated: inside of an odd number of "not"
static const char NEVER[] = "!";
typedef struct { Buf b; int n; bool never; } Terms;                                        // conditions of one operator, comma-separated

static void condition(Buf *out, const char *key, const char *value) { // {"key":"value"}
    JW w = {0};
    jw_obj(&w); jw_kstr(&w, key, value); jw_end_obj(&w);
    buf_str(out, w.b.p);
    buf_free(&w.b);
}
static void condition_num(Buf *out, const char *key, i64 v) { buf_fmt(out, "{\"%s\":%lld}", key, (long long)v); }
static void header(Buf *out, const char *name, const char *value) {
    if (value) buf_fmt(out, "{\"header\":[\"%s\",\"%s\"]}", name, value);
    else buf_fmt(out, "{\"header\":[\"%s\"]}", name);
}
static void join(Buf *out, const char *op, Terms *t) { // one condition stands alone
    const bool not = !strcmp(op, "NOT");
    if (t->never && !not && (*op == 'A' || !t->n)) buf_str(out, NEVER);
    else if (t->n == 1 && !not) buf_str(out, t->b.p);
    else if (t->n) buf_fmt(out, "{\"operator\":\"%s\",\"conditions\":[%s]}", op, t->b.p);
    buf_free(&t->b);
}
static bool add(Terms *t, Buf *one) { // takes one; empty ones say nothing
    const bool any = one->n, never = any && str_eq(one->p, NEVER);
    t->never |= never;
    if (any && !never) buf_fmt(&t->b, "%s%s", t->n++ ? "," : "", one->p);
    buf_free(one);
    return any;
}

static void date(Buf *out, const char *key, i64 t) { char iso[24]; time_iso(iso, t); condition(out, key, iso); }

static bool starts(const char *name, const char *v) { return str_ifind(name, v) == name; }
static void operator(Parse *P, const char *op, const char *v, Buf *out) {
    static const struct { const char *word, *kw; bool off; } IS[] = {
        {"unread", "$seen", true}, {"read", "$seen", false}, {"starred", "$flagged", false}, {"flagged", "$flagged", false}, {"unstarred", "$flagged", true},
        {"pinned", "$pinned", false}, {"answered", "$answered", false}, {"replied", "$answered", false}, {"unanswered", "$answered", true},
        {"forwarded", "$forwarded", false}, {"draft", "$draft", false}, {"muted", "$muted", false}, {"important", "$important", false}};
    static const struct { const char *word; Role role; } PLACES[] = {
        {"inbox", ROLE_INBOX}, {"archive", ROLE_ARCHIVE}, {"sent", ROLE_SENT}, {"drafts", ROLE_DRAFTS}, {"trash", ROLE_TRASH}, {"bin", ROLE_TRASH},
        {"spam", ROLE_JUNK}, {"junk", ROLE_JUNK}, {"snoozed", ROLE_SNOOZED}, {"scheduled", ROLE_SCHEDULED}, {"templates", ROLE_TEMPLATES}};
    static const char *const FILES[] = {"pdf", "invite", "invitation", "image", "picture", "photo", "document", "spreadsheet"};
    const Account *me = account_get(P->account);
    if (!*v) return;
    if (!strcmp(op, "from:") || !strcmp(op, "cc:") || !strcmp(op, "subject:") || !strcmp(op, "to:")) {
        char key[10];
        snprintf(key, sizeof key, "%.*s", (int)strlen(op) - 1, op);
        const char *what = str_ieq(v, "me") && me && op[0] != 's' ? me->email : v;
        if (strcmp(op, "to:")) { condition(out, key, what); return; }
        Terms t = {0};
        Buf a = {0}, b = {0};
        condition(&a, "to", what); condition(&b, "cc", what);
        add(&t, &a); add(&t, &b);
        join(out, "OR", &t);
    } else if (!strcmp(op, "filename:")) {
        if (P->negated) { buf_str(out, NEVER); return; }
        Terms t = {0};
        Buf a = {0}, b = {0};
        buf_str(&a, "{\"hasAttachment\":true}"); condition(&b, "text", v);
        add(&t, &a); add(&t, &b);
        join(out, "AND", &t);
    } else if (!strcmp(op, "is:")) {
        for (int i = 0; i < COUNT(IS); i++) if (str_ieq(v, IS[i].word)) condition(out, IS[i].off ? "notKeyword" : "hasKeyword", IS[i].kw);
        if (str_ieq(v, "signed")) header(out, "Content-Type", "multipart/signed");
        if (str_ieq(v, "encrypted")) header(out, "Content-Type", "multipart/encrypted");
        if (str_ieq(v, "snoozed")) operator(P, "in:", v, out); // there they lie
        if (str_ieq(v, "newsletter")) header(out, "List-Unsubscribe", NULL);
        if (str_ieq(v, "notification")) header(out, "Auto-Submitted", NULL);
    } else if (!strcmp(op, "has:")) {
        if (str_ieq(v, "star")) condition(out, "hasKeyword", "$flagged");
        else if (str_ieq(v, "label")) {
            Terms t = {0};
            for (int i = 0; i < label_count(); i++) { Buf k = {0}; condition(&k, "hasKeyword", label_at(i)->keyword); add(&t, &k); }
            join(out, "OR", &t);
        } else if (str_ieq(v, "attachment") || str_ieq(v, "attachments") || str_ieq(v, "file")) buf_str(out, "{\"hasAttachment\":true}");
        else if (P->negated) { for (int i = 0; i < COUNT(FILES); i++) if (str_ieq(v, FILES[i])) buf_str(out, NEVER); }
        else if (str_ieq(v, "pdf")) buf_str(out, "{\"operator\":\"AND\",\"conditions\":[{\"hasAttachment\":true},{\"text\":\"pdf\"}]}");
        else for (int i = 0; i < COUNT(FILES); i++) if (str_ieq(v, FILES[i])) buf_str(out, "{\"hasAttachment\":true}");
    } else if (!strcmp(op, "in:")) {
        if (str_ieq(v, "anywhere") || str_ieq(v, "all")) { P->hidden = true; return; }
        Role role = ROLE_NONE;
        for (int i = 0; i < COUNT(PLACES); i++) if (str_ieq(v, PLACES[i].word)) role = PLACES[i].role;
        Terms t = {0};
        for (int i = 0; i < box_count(); i++) {
            const Mailbox *b = box_at(i);
            if (b->account != P->account || !b->jid || *b->jid == '#' || !(role ? b->role == role : starts(b->name, v))) continue;
            Buf k = {0};
            condition(&k, "inMailbox", b->jid);
            add(&t, &k);
            P->hidden |= b->role == ROLE_TRASH || b->role == ROLE_JUNK;
        }
        if (!t.n) condition(out, "hasKeyword", "$nothing"); // no such mailbox here. Some servers refuse a question for one without a name
        join(out, "OR", &t);
    } else if (!strcmp(op, "label:")) {
        Terms t = {0};
        for (int i = 0; i < label_count(); i++) {
            Buf k = {0};
            if (starts(label_at(i)->name, v)) condition(&k, "hasKeyword", label_at(i)->keyword);
            add(&t, &k);
        }
        if (!t.n) condition(out, "hasKeyword", v);
        join(out, "OR", &t);
    } else if (!strcmp(op, "larger:") || !strcmp(op, "smaller:")) {
        char *e;
        double k = strtod(v, &e);
        if (e == v || !(k >= 0) || k > 1e9) return;
        int u = tolower((u8)*e);
        i64 size = (i64)(k * (u == 'g' ? 1 << 30 : u == 'm' ? 1 << 20 : u == 'k' ? 1 << 10 : 1));
        condition_num(out, op[0] == 'l' ? "minSize" : "maxSize", size);
    } else {
        i64 from, to;
        if (!search_day(v, time(NULL), &from, &to)) return;
        if (!strcmp(op, "after:")) date(out, "after", from);
        else if (!strcmp(op, "before:")) date(out, "before", from);
        else {
            Terms t = {0};
            Buf a = {0}, b = {0};
            date(&a, "after", from); date(&b, "before", to);
            add(&t, &a); add(&t, &b);
            join(out, "AND", &t);
        }
    }
}
static void spaces(Parse *P) { while (P->p < P->end && (*P->p == ' ' || *P->p == '\t' || *P->p == '\n')) P->p++; }
static bool take_word(Parse *P, const char *w) {
    size_t n = strlen(w);
    if ((size_t)(P->end - P->p) < n || memcmp(P->p, w, n) || (P->p + n < P->end && P->p[n] != ' ' && P->p[n] != '(')) return false;
    P->p += n;
    return true;
}
static void parse_and(Parse *P, Buf *out);
static bool phrase(const char *v) { // more than one word, as search.c would see it: servers do not agree what that means
    int words = 0;
    bool in = false;
    for (; *v; v++) {
        const u8 c = (u8)*v;
        const bool word = c >= 0x80 || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z');
        if (c >= 0xE3 && c <= 0xEC) return true; // scripts without spaces: every sign is a word
        words += word && !in, in = word;
    }
    return words > 1;
}
static bool parse_term(Parse *P, Buf *out) { // false: nothing there
    static const char *const OPS[] = {"from:", "to:", "cc:", "subject:", "has:", "is:", "in:", "label:", "before:", "after:", "on:", "larger:", "smaller:", "filename:"};
    spaces(P);
    if (P->p >= P->end || *P->p == ')') return false;
    if (P->depth > 40) { P->p = P->end; return false; }
    if ((*P->p == '-' && P->p + 1 < P->end && P->p[1] != ' ') || take_word(P, "NOT")) {
        if (*P->p == '-') P->p++;
        Terms t = {0};
        Buf k = {0};
        P->depth++;
        P->negated = !P->negated;
        bool any = parse_term(P, &k);
        P->negated = !P->negated;
        P->depth--;
        add(&t, &k);
        join(out, "NOT", &t);
        return any;
    }
    if (*P->p == '(') {
        P->p++;
        P->depth++;
        parse_and(P, out);
        P->depth--;
        spaces(P);
        if (P->p < P->end && *P->p == ')') P->p++;
        return true;
    }
    const char *op = NULL;
    for (int i = 0; i < COUNT(OPS) && !op; i++) if (str_istarts(P->p, OPS[i])) op = OPS[i];
    if (op) P->p += strlen(op);
    bool quoted = P->p < P->end && *P->p == '"';
    const char *s = P->p += quoted;
    while (P->p < P->end && (quoted ? *P->p != '"' : *P->p != ' ' && *P->p != ')')) P->p++;
    char *v = xstrndup(s, (size_t)(P->p - s));
    if (quoted && P->p < P->end) P->p++;
    if (op) operator(P, op, v, out);
    else if (*v && P->negated && phrase(v)) buf_str(out, NEVER);
    else if (*v) condition(out, "text", v);
    free(v);
    return true;
}
static bool parse_or(Parse *P, Buf *out) {
    Terms t = {0};
    Buf k = {0};
    if (!parse_term(P, &k)) { buf_free(&k); return false; }
    bool all = !add(&t, &k); // one of them says nothing: then every letter will do
    while (spaces(P), take_word(P, "OR") && parse_term(P, &k)) all |= !add(&t, &k);
    if (all) buf_free(&t.b); else join(out, "OR", &t);
    return true;
}
static void parse_and(Parse *P, Buf *out) {
    Terms t = {0};
    for (;;) {
        const char *at = P->p;
        Buf k = {0};
        bool any = parse_or(P, &k);
        add(&t, &k);
        if (!any && (P->p == at || P->p >= P->end || *P->p == ')')) break;
    }
    join(out, "AND", &t);
}
char *jmap_search_filter(int account, const char *query) {
    Parse P = {.p = query ? query : "", .account = account};
    P.end = P.p + strlen(P.p);
    Buf out = {0};
    parse_and(&P, &out);
    while (P.p < P.end) { // a ")" too many
        P.p++;
        Terms t = {0};
        Buf more = {0};
        parse_and(&P, &more);
        add(&t, &out); add(&t, &more);
        join(&out, "AND", &t);
    }
    if (!out.n || str_eq(out.p, NEVER)) { buf_free(&out); return NULL; }
    if (P.hidden) return out.p;
    JW other = {0};
    int n = 0;
    jw_arr(&other);
    for (int i = 0; i < box_count(); i++) {
        const Mailbox *b = box_at(i);
        if (b->account == account && (b->role == ROLE_TRASH || b->role == ROLE_JUNK) && b->jid && *b->jid != '#') { jw_str(&other, b->jid); n++; }
    }
    jw_end_arr(&other);
    if (n) {
        Buf all = {0};
        buf_fmt(&all, "{\"operator\":\"AND\",\"conditions\":[%s,{\"inMailboxOtherThan\":%s}]}", out.p, other.b.p);
        buf_free(&out);
        out = all;
    }
    buf_free(&other.b);
    return out.p;
}
