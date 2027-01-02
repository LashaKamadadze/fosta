// Sending: what to ask before, the postmark, taking it back, and sending later.
#include "app/compose.h"
#include "app/shell.h"
#include "base/loop.h"
#include "pim/pim.h"
#include <math.h>
#include <time.h>

// ── Times ───────────────────────────────────────────────────────
static i64 on_day(i64 now, int days, int hour, int min) {
    time_t n = (time_t)now;
    struct tm t;
    localtime_r(&n, &t);
    t.tm_mday += days, t.tm_hour = hour, t.tm_min = min, t.tm_sec = 0, t.tm_isdst = -1;
    return mktime(&t);
}
static void add_time(When *out, int *n, int max, const char *name, i64 t) {
    if (*n < max) { snprintf(out[*n].name, sizeof out->name, "%s", name); out[(*n)++].t = t; }
}
int times_later(i64 now, When *out, int max) {
    time_t s = (time_t)now;
    struct tm t;
    localtime_r(&s, &t);
    int n = 0, monday = (8 - t.tm_wday) % 7 ? (8 - t.tm_wday) % 7 : 7;
    if (t.tm_hour < 6) add_time(out, &n, max, tr("This morning"), on_day(now, 0, 8, 0));
    else if (t.tm_hour < 12) add_time(out, &n, max, tr("This afternoon"), on_day(now, 0, 14, 0));
    if (t.tm_hour < 17) add_time(out, &n, max, tr("This evening"), on_day(now, 0, 18, 0));
    add_time(out, &n, max, tr("Tomorrow morning"), on_day(now, 1, 8, 0));
    add_time(out, &n, max, tr("Tomorrow afternoon"), on_day(now, 1, 14, 0));
    if (monday > 1) add_time(out, &n, max, tr("Monday morning"), on_day(now, monday, 8, 0));
    return n;
}
int times_remind(i64 now, When *out, int max) {
    int n = 0;
    add_time(out, &n, max, tr("Tomorrow"), on_day(now, 1, 9, 0));
    add_time(out, &n, max, tr("In three days"), on_day(now, 3, 9, 0));
    add_time(out, &n, max, tr("In a week"), on_day(now, 7, 9, 0));
    add_time(out, &n, max, tr("In two weeks"), on_day(now, 14, 9, 0));
    return n;
}
void time_words(char *out, int n, i64 when) {
    time_t a = time(NULL), b = (time_t)when;
    struct tm now, t;
    localtime_r(&a, &now);
    localtime_r(&b, &t);
    char clock[24];
    time_clock(clock, sizeof clock, when);
    i64 today = on_day(a, 0, 0, 0);
    if (when >= today && when < on_day(a, 1, 0, 0)) snprintf(out, (size_t)n, "%s %s", tr("today"), clock);
    else if (when >= today && when < on_day(a, 2, 0, 0)) snprintf(out, (size_t)n, "%s %s", tr("tomorrow"), clock);
    else snprintf(out, (size_t)n, "%s %d %s, %s", tr_weekday(t.tm_wday, true), t.tm_mday, tr_month(t.tm_mon, true), clock);
}
bool parse_clock(const char *s, int *minutes) { // "8", "8:30", "17.45", "0830", "5pm"
    while (*s == ' ') s++;
    int digits = 0, h = 0, m = 0;
    while (*s >= '0' && *s <= '9' && digits < 4) h = h * 10 + *s++ - '0', digits++;
    if (!digits || (*s >= '0' && *s <= '9')) return false;
    if (digits > 2) m = h % 100, h /= 100;
    else if (*s == ':' || *s == '.') {
        s++;
        for (digits = 0; *s >= '0' && *s <= '9' && digits < 2; digits++) m = m * 10 + *s++ - '0';
        if (digits != 2) return false;
    }
    while (*s == ' ') s++;
    if ((*s | 32) == 'p' || (*s | 32) == 'a') {
        if (h < 1 || h > 12) return false;
        h = h % 12 + ((*s | 32) == 'p' ? 12 : 0);
        s++;
        if ((*s | 32) == 'm') s++;
    }
    while (*s == ' ') s++;
    if (*s || h > 23 || m > 59) return false;
    *minutes = h * 60 + m;
    return true;
}

// ── Does the letter speak of an attachment? ─────────────────────
bool mentions_attachment(const char *text) {
    // Beginnings of words; "=" in front asks for the whole word
    static const char *const words[] = {
        "attach", "enclosed", "=enclosing",
        "მიმაგრ", "მივამაგრ", "ვამაგრ", "დანართ", "თანდართ", "დავურთ", "ვურთავ", "დართულ", "ერთვის", "ერთვოდ", "დაერთ", "=ახლავს",
        "прикреп", "прикладыв", "прилага", "приложил", "приложен", "вложен", "вложил",
        "anhang", "anhäng", "angehäng", "angehang", "beigefüg", "=anbei", "=anlage", "=anlagen", "beiliegend",
    };
    static const char *const never[] = {"приложени", "attaché", "attache", "attachment style"};
    const char *end = text + strlen(text);
    // "I am sending you the file": neither word says it alone
    static const char *const sending[] = {"გიგზავნ", "გამოგიგზავნ", "ვაგზავნ", "ვუგზავნ"}, *const things[] = {"ფაილ", "დოკუმენტ", "ფოტო", "სურათ"};
    bool at_line = true, quoted = false, sends = false, thing = false;
    char low[96];
    for (const char *p = text; p < end;) {
        if (at_line) quoted = *p == '>';
        const char *from = p;
        u32 cp = utf8_next(&p, end);
        at_line = cp == '\n';
        if (!cp_is_word(cp)) continue;
        int n = 0;
        for (const char *q = from; q < end;) {
            const char *was = q;
            cp = utf8_next(&q, end);
            if (!cp_is_word(cp)) { q = was; p = q; break; }
            if (n < 88) n += utf8_put(low + n, cp_lower(cp));
            p = q;
        }
        low[n] = 0;
        if (quoted) continue;
        bool no = false;
        for (int i = 0; i < COUNT(never); i++) no |= i == 0 ? str_starts(low, never[i]) : str_eq(low, never[i]);
        if (no) continue;
        for (int i = 0; i < COUNT(sending); i++) sends |= str_starts(low, sending[i]);
        for (int i = 0; i < COUNT(things); i++) thing |= str_starts(low, things[i]);
        if (sends && thing) return true;
        for (int i = 0; i < COUNT(words); i++) if (words[i][0] == '=' ? str_eq(low, words[i] + 1) : str_starts(low, words[i])) return true;
    }
    return false;
}

// ── What to ask before it goes ──────────────────────────────────
static void problem_free(Problem *p) { free(p->title), free(p->text), free(p->better), free(p->doubts); }
void send_problems_free(Composer *c) {
    for (int i = 0; i < c->problems.n; i++) problem_free(&c->problems.v[i]);
    c->problems.n = 0;
}
static void problem(Composer *c, Problem p, const char *title, const char *text) {
    p.title = xstrdup(title);
    p.text = xstrdup(text);
    vec_push(&c->problems, p);
}
static u64 goes_to(Composer *c);
static bool is_mine(const char *email) {
    for (int i = 0; i < account_count(); i++) {
        const Account *a = account_at(i);
        if (str_ieq(a->email, email)) return true;
        for (int k = 0; k < a->identities.n; k++) if (str_ieq(a->identities.v[k].email, email)) return true;
    }
    return false;
}
static bool public_domain(const char *d) {
    static const char *const known[] = {"gmail.com", "googlemail.com", "hotmail.com", "outlook.com", "yahoo.com", "icloud.com", "me.com", "live.com", "proton.me",
                                        "protonmail.com", "mail.ru", "yandex.ru", "gmx.de", "gmx.net", "web.de", "t-online.de", "aol.com", "fastmail.com"};
    for (int i = 0; i < COUNT(known); i++) if (str_ieq(d, known[i])) return true;
    return false;
}
// New to us, but nearly the same as somebody we write to: that one
static bool known_twin(const Addr *a, char *out, int n) {
    if (contact_by_email(a->email)) return false;
    Addr found[24];
    int k = contact_complete(a->email, found, COUNT(found));
    for (int i = 0; i < k; i++) if (str_ieq(found[i].email, a->email)) return false; // written to before
    const char *at = strchr(a->email, '@');
    if (!at || at - a->email < 3) return false;
    char start[4] = "";
    memcpy(start, a->email, 3);
    k = contact_complete(start, found, COUNT(found));
    for (int i = 0; i < k; i++) {
        const char *e = found[i].email, *fat = e ? strchr(e, '@') : NULL;
        if (!fat || is_mine(e)) continue;
        bool same_name = fat - e == at - a->email && !strncasecmp(e, a->email, (size_t)(at - a->email));
        // One letter off in front of the same @: "nino.berdze@post.example"
        bool near = false;
        if (str_ieq(fat, at)) {
            int la = (int)(at - a->email), lb = (int)(fat - e), p = 0, s = 0;
            while (p < la && p < lb && (a->email[p] | 32) == (e[p] | 32)) p++;
            while (s < la - p && s < lb - p && (at[-1 - s] | 32) == (fat[-1 - s] | 32)) s++;
            near = MAX(la, lb) - p - s <= 1 && abs(la - lb) <= 1 && la >= 5;
        }
        if ((same_name && at - a->email >= 6) || near) { snprintf(out, (size_t)n, "%s", e); return true; }
    }
    return false;
}
static bool blank(const char *s) { return !s || !s[strspn(s, " \t\r\n")]; }

// Whose certificate may have been withdrawn, and nobody knows. By name: "Send anyway" is said of these people, and of nobody else
static const char *name_and_address(Arena *a, const CertUnsure *u) { // two may have one name, and a name is what somebody says of himself
    const char *name = person_name(u->email, u->name);
    return str_ieq(name, u->email) ? u->email : arena_printf(a, "%s <%s>", arena_clip(a, name, 80), u->email);
}
static void certs_question(Composer *c) {
    enum { ALONE = 3 }; // so many each with a line of his own
    CertsUnsure all = {0};
    Arena words = {0};
    certs_unsure(c, &all);
    int others = 0;
    for (int i = 0; i < all.n; i++) others += !all.v[i].mine;
    Vec(bool) said = {0};
    for (int i = 0; i < all.n; i++) vec_push(&said, false);
    for (int i = 0; i < all.n; i++) {
        const CertUnsure *u = &all.v[i];
        if (said.v[i]) continue;
        char title[700];
        if (lists_mean(&u->list) == LISTS_GONE) { // the others that he may have are known to be of no use, or it would be one of them
            snprintf(title, sizeof title, tr("%s: the certificate was withdrawn"), person_name(u->email, u->name));
            problem(c, (Problem){.fix = FIX_NONE, .stops = true}, title, tr("The letter cannot be encrypted for everyone. Turn encryption off, or ask them for their key."));
            continue;
        }
        Vec(int) same = {0}; // those of whom the same is to be said
        for (int k = i; k < all.n && (k == i || (others > ALONE && !u->mine)); k++) {
            const CertUnsure *o = &all.v[k];
            if (k == i || (!o->mine && lists_mean(&o->list) != LISTS_GONE && o->list.coming == u->list.coming && (u->list.coming || (o->list.is == u->list.is && o->list.why == u->list.why)))) vec_push(&same, k), said.v[k] = true;
        }
        const char *why = u->list.coming ? tr("The issuer’s list has not come yet.") : smime_list_why(&u->list);
        Buf text = {0};
        if (u->mine) snprintf(title, sizeof title, "%s", tr("It is not known whether your own certificate was withdrawn"));
        else if (same.n == 1) snprintf(title, sizeof title, tr("It is not known whether the certificate of %s was withdrawn"), name_and_address(&words, u));
        else {
            snprintf(title, sizeof title, tr("Of these %d people it is not known whether their certificate was withdrawn"), same.n);
            for (int k = 0; k < same.n; k++) buf_fmt(&text, "%s%s", k ? ", " : "", name_and_address(&words, &all.v[same.v[k]]));
            buf_str(&text, ". ");
        }
        buf_fmt(&text, "%s%s%s%s%s", why, *why ? " " : "", tr("If the certificate was withdrawn, someone else could read the letter."), u->list.is == LIST_NOWHERE ? " " : "", u->list.is == LIST_NOWHERE ? tr("This is asked only once.") : "");
        Problem p = {.fix = FIX_NONE, .doubts = xcalloc((size_t)same.n, sizeof *p.doubts), .n_doubts = same.n};
        for (int k = 0; k < same.n; k++) memcpy(p.doubts[k], all.v[same.v[k]].doubt, sizeof *p.doubts);
        problem(c, p, title, text.p);
        buf_free(&text), vec_free(&same);
    }
    vec_free(&said), vec_free(&all), arena_free(&words);
}

// ── "Send anyway" ───────────────────────────────────────────────
// It is said of what stood on the screen, to its end, about this letter as it was then. Everything else is asked
static u64 letter_state(Composer *c) { // by what somebody writes in it: neither the program getting it ready nor a file whose size is known only now makes it another one
    const Draft *d = &c->d;
    u64 h = hash_bytes((i64[]){editor_version(c->ed), editor_version(c->sig), c->quote ? editor_version(c->quote) : 0, c->quote_gone, d->plain, d->ask_receipt, d->priority, d->remind_at}, 8 * sizeof(i64), goes_to(c));
    return hash_bytes(c->subject.p ? c->subject.p : "", c->subject.n, h);
}
void send_approved_free(Composer *c) { for (int i = 0; i < c->approved.n; i++) free(c->approved.v[i]); vec_free(&c->approved); }
char **send_approved(Composer *c) {
    Vec(char *) out = {0};
    if (c->approved.n && c->approved_for != letter_state(c)) send_approved_free(c);
    for (int i = 0; i < c->approved.n; i++) vec_push(&out, xstrdup(c->approved.v[i]));
    vec_push(&out, NULL);
    return out.v;
}
static char *problem_words(const Problem *p) { Buf b = {0}; buf_fmt(&b, "%s\n%s", p->title, p->text); return b.p; }
static void approve(Composer *c) {
    if (c->approved_for != letter_state(c)) send_approved_free(c);
    c->approved_for = letter_state(c);
    for (int i = 0; i < c->problems.n; i++) {
        const Problem *p = &c->problems.v[i];
        vec_push(&c->approved, problem_words(p));
        for (int k = 0; k < p->n_doubts; k++) vec_push(&c->approved, xstrdup(p->doubts[k])), smime_known(p->doubts[k]);
    }
}
static void drop_approved(Composer *c) {
    char **asked = send_approved(c);
    for (int i = c->problems.n; i-- > 0;) {
        char *is = problem_words(&c->problems.v[i]);
        bool known = false;
        for (int k = 0; asked[k] && !c->problems.v[i].stops && !c->problems.v[i].n_doubts; k++) known |= str_eq(asked[k], is); // about certificates it is known by the doubt: two people may have one name
        if (known) problem_free(&c->problems.v[i]), vec_del(&c->problems, i);
        free(is);
    }
    for (int i = 0; asked[i]; i++) free(asked[i]);
    free(asked);
}

void send_check(Composer *c) {
    secret_sends(c);
    send_problems_free(c);
    char t[700], s[900];
    const Draft *d = &c->d;
    for (int f = 0; f < FL_N; f++) field_commit(c, f);
    letter_collect(c);
    if (!recipients(c)) problem(c, (Problem){.fix = FIX_TO, .stops = true}, tr("Who is it for?"), tr("Write a name or an address in the first line."));

    if (!account_count()) problem(c, (Problem){.fix = FIX_NONE, .stops = true}, tr("There is no account yet"), tr("Add one in the settings, then send the letter."));

    if (letter_nobody(c)) {
        c->show_from = true;
        if (d->from) snprintf(t, sizeof t, tr("You can no longer send as %.200s"), d->from); else snprintf(t, sizeof t, "%s", tr("The sender you chose is no longer there"));
        problem(c, (Problem){.fix = FIX_NONE, .stops = true}, t, tr("Choose another one in the line From."));
    }
    const Addrs *lists[] = {&d->to, &d->cc, &d->bcc, &d->reply_to};
    for (int f = 0; f < 4; f++) for (int i = 0; i < lists[f]->n; i++) {
        const Addr *a = &lists[f]->v[i];
        char better[256];
        if (!addr_valid(a->email)) {
            snprintf(t, sizeof t, tr("“%.120s” is not a complete address"), a->email);
            problem(c, (Problem){.fix = FIX_TO, .field = f, .index = i, .stops = true}, t, tr("An address looks like this: name@example.com."));
        } else if (addr_better(a->email, better, sizeof better)) {
            snprintf(t, sizeof t, tr("Did you mean %s?"), better);
            snprintf(s, sizeof s, tr("You wrote %s."), a->email);
            problem(c, (Problem){.fix = FIX_DOMAIN, .field = f, .index = i, .better = xstrdup(better)}, t, s);
        } else if (f < 3 && known_twin(a, better, sizeof better)) {
            snprintf(t, sizeof t, tr("%s is new to you"), a->email);
            snprintf(s, sizeof s, tr("You usually write to %s."), better);
            problem(c, (Problem){.fix = FIX_DOMAIN, .field = f, .index = i, .better = xstrdup(better)}, t, s);
        }
    }

    // Only what was written here, not what is quoted
    Buf own = {0};
    buf_str(&own, c->subject.p ? c->subject.p : "");
    buf_ch(&own, '\n');
    (d->plain ? editor_text : editor_plain)(c->ed, &own);
    int files = 0;
    for (int i = 0; i < d->files.n; i++) files += !d->files.v[i].cid;
    bool nothing = blank(own.p) && !d->files.n && c->quote_gone;
    if (nothing) problem(c, (Problem){.fix = FIX_NONE}, tr("The letter is empty"), tr("It has no subject and no text."));
    else if (blank(d->subject)) problem(c, (Problem){.fix = FIX_SUBJECT}, tr("There is no subject"), tr("A few words help to find the letter again."));
    if (!files && !d->as_attachment && mentions_attachment(own.p))
        problem(c, (Problem){.fix = FIX_ATTACH}, tr("You mention an attachment"), tr("But nothing is attached."));
    static const char *const left[] = {"{first name}", "{last name}", "{name}", "{email}", "{my name}", "{my first name}"};
    const char *open = NULL; // it need not be the first bracket (926)
    for (const char *p = own.p; !open && (p = strchr(p, '{')); p++) for (int i = 0; i < COUNT(left); i++) if (str_istarts(p, left[i])) open = p;
    if (open) {
        snprintf(t, sizeof t, tr("“%.*s” is still in the text"), (int)strcspn(open, "}") + 1, open);
        problem(c, (Problem){.fix = FIX_NONE}, t, tr("The template did not know what to put there."));
    }
    buf_free(&own);

    if (d->reply_to_email) {
        // Everybody so far is from our own house, and now somebody is not
        const Email *e = email_get(d->reply_to_email);
        const Identity *me = letter_identity(c);
        const char *home = me ? domain_of(me->email) : "";
        if (e && *home && !public_domain(home)) {
            bool all_home = true, any = false;
            const Addrs *was[] = {&e->from, &e->to, &e->cc};
            for (int f = 0; f < 3; f++) for (int i = 0; i < was[f]->n; i++) any = true, all_home &= str_ieq(domain_of(was[f]->v[i].email), home);
            for (int f = 0; f < 3 && any && all_home; f++) for (int i = 0; i < lists[f]->n; i++) {
                const char *who = lists[f]->v[i].email;
                if (!addr_valid(who) || str_ieq(domain_of(who), home)) continue;
                snprintf(t, sizeof t, tr("%s is outside %s"), who, home);
                problem(c, (Problem){.fix = FIX_NONE}, t, tr("Everyone else in this conversation is inside."));
                all_home = false;
                break;
            }
        }
        if (d->to.n + d->cc.n >= 8) {
            snprintf(t, sizeof t, tr("This goes to %d people"), recipients(c));
            problem(c, (Problem){.fix = FIX_NONE}, t, tr("Does everyone need it?"));
        }
    }
    // In the field under a letter there is no room to say more than a line, and one press sends: it is asked there
    const char *secret = c->under && !d->encrypt && c->about != ABOUT_MISSING ? compose_secret_note(c) : NULL;
    if (secret) problem(c, (Problem){.fix = FIX_NONE}, tr("Send it unencrypted?"), secret);
    if (d->encrypt && beside_there(c)) problem(c, (Problem){.fix = FIX_NONE}, tr("A newer version of this letter is in Drafts."), tr("An unencrypted copy of this letter may be in Drafts. Look there, and delete it.")); // he may not have read it yet
    const Addr *missing = NULL;
    if (d->encrypt && recipients(c) && !can_encrypt(c, &missing)) {
        const char *gone = missing ? key_withdrawn(missing->email) : NULL;
        if (missing) snprintf(t, sizeof t, gone ? tr("%s: the certificate was withdrawn") : tr("%s has no key"), person_name(missing->email, missing->name));
        else snprintf(t, sizeof t, "%s", tr("Some use OpenPGP, others S/MIME"));
        if (missing && c->advice >= AC_DOUBTFUL) problem(c, (Problem){.fix = FIX_KEYS, .stops = true}, tr("Their keys came by mail and were not checked"), tr("Use them for this letter, or turn encryption off."));
        else problem(c, (Problem){.fix = FIX_NONE, .stops = true}, t, gone ? gone : tr("The letter cannot be encrypted for everyone. Turn encryption off, or ask them for their key."));
    }
    if (!missing) certs_question(c);
    bool stops;
    char much[768];
    if (files_too_much(c, &stops, much, sizeof much)) problem(c, (Problem){.fix = FIX_NONE, .stops = stops}, stops ? tr("The files are too large") : tr("The files are very large"), much);
    for (int i = 0; i < d->files.n; i++) if (file_failed(c, i)) {
        snprintf(t, sizeof t, tr("“%.120s” could not be uploaded"), d->files.v[i].name);
        problem(c, (Problem){.fix = FIX_NONE, .stops = true}, t, tr("Try it again or remove it."));
    }
}

// ── Off it goes ─────────────────────────────────────────────────
static struct { int outbox; Place place; const char *before; double at, until; } last_sent; // before: what undo would have taken back then

// What was just done with a letter is said, or shown, when the disk has it for certain: mostly in the same moment. Else the power could go right after "Sent to", and the letter is nowhere, or
// after Undo, and it goes. slow: it takes long, and that is said meanwhile
typedef struct { u64 when; double waited, last; bool slow, any; int box; void (*fn)(void *user, int is); void *user; } Certain; // box: the letter in the outbox; is: as mail_certain has it, 0 when it takes long. any: that is over also when the disk takes nothing
static void certain_look(void *p) {
    Certain *c = p;
    if (!c->when && (c->any || mail_sent_kept(mail_sent_as(c->box)))) c->when = mail_certain_when(); // of one that was sent the files as well
    const int is = c->when ? mail_certain(c->when) : 0;
    if (is <= 0 && !(is && c->any)) {
        const double now_ = now_s(); // only while the loop runs: after it has stood still, as at the end of the program, the disk may have been through for long
        c->waited += MIN(now_ - c->last, .05), c->last = now_;
        if (!c->slow && !app_run.quitting && (is || c->waited > 2)) c->slow = true, c->fn(c->user, 0);
        loop_timer(is ? 2 : c->slow ? c->when ? .1 : .5 : .005, certain_look, c);
        return;
    }
    const Certain now = *c;
    free(c);
    now.fn(now.user, is);
}
static void once_certain(void (*fn)(void *, int), bool any, int box, void *user) {
    Certain *c = xcalloc(1, sizeof *c);
    *c = (Certain){.last = now_s(), .any = any, .box = box, .fn = fn, .user = user};
    certain_look(c);
}
static void undo_it(void *user);
typedef struct { int box; bool back, later; double undo, at; char text[500]; } Said; // back: it was taken back before it was said
static Vec(Said *) saids;
static void sent_said(void *p, int certain) {
    Said *s = p;
    void *user = (void *)(intptr_t)s->box;
    const double left = s->undo - (now_s() - s->at);
    if (!s->back && app.ui && !app.locked) { // nobody is named on the lock
        char unsaved[300];
        Arena arena = {0};
        const char *its = NULL; // the one that is named is meant: others may wait as well
        for (int i = 0; i < outbox_count(); i++) if (outbox_at(i).id == s->box) its = outbox_at(i).subject;
        if (its && *its) snprintf(unsaved, sizeof unsaved, tr("“%.90s” is not saved on the disk yet."), arena_clip(&arena, its, 80));
        else snprintf(unsaved, sizeof unsaved, "%s", tr("This letter is not saved on the disk yet."));
        arena_free(&arena);
        const char *say = certain ? s->text : unsaved;
        const bool undo = s->later || left > 0;
        if (!undo || !ui_toast_reword(app.ui, say, s->later ? 0 : left, undo_it, user)) { // in place: he may be pressing Undo just now
            toast_gone(undo_it, user);
            if (!undo) ui_toast(app.ui, say, NULL, NULL, NULL); else if (s->later) ui_toast(app.ui, say, tr("Undo"), undo_it, user); else ui_toast_for(app.ui, say, tr("Undo"), left, undo_it, user);
        }
        ui_repaint(app.ui);
    }
    if (!certain) return;
    for (int i = 0; i < saids.n; i++) if (saids.v[i] == s) { vec_del(&saids, i); break; }
    if (!saids.n) vec_free(&saids);
    free(s);
}
typedef struct { Draft d; int taken_back; bool large; double at; char *said; } Back; // where the disk takes nothing it opens too, and it is said that the letter may still go (1125)
static Vec(Back *) opening; // they wait for the disk
bool sent_opens(const Draft *d) { // an older copy of it, read after a start, does not open beside it
    for (int i = 0; i < opening.n; i++) {
        const Draft *b = &opening.v[i]->d;
        if (*b->letter && *d->letter ? str_eq(b->letter, d->letter) : b->mark && str_eq(b->mark, d->mark)) return true;
    }
    return false;
}
static void back_opens(void *p, int certain) {
    Back *b = p;
    if (!certain) { if (!b->said && app.ui) ui_toast(app.ui, tr("The disk is slow. The letter opens in a moment."), NULL, NULL, NULL); return; }
    if (b->said) { if (app.ui) ui_toast(app.ui, certain > 0 ? b->said : tr("You took this letter back, but the disk is full and cannot note it. Keep Fosta open until there is room, or the letter may still be sent."), NULL, NULL, NULL); }
    else {
        if (certain < 0) mail_unsend_unsure(&b->d, true);
        const bool busy = now_s() - b->at > .5 && (app.locked || compose_busy(NULL)); // somebody writes something else by now: the next key is not meant for this one
        Composer *c = busy ? compose_aside(&b->d) : compose_open(&b->d);
        c->taken_back = b->taken_back, c->touched = c->dirty = true;
        if (!busy) c->focus_next = 3;
        if (b->large && !busy) c->place = PLACE_LARGE;
        compose_save(c);
        if (busy && app.ui && !app.locked) ui_toast(app.ui, tr("The letter you were writing is back."), NULL, NULL, NULL);
        for (int i = opening.n; i-- > 0;) if (opening.v[i] == b) vec_del(&opening, i);
        if (!opening.n) vec_free(&opening);
    }
    free(b->said), free(b);
}
static void take_back(void *user) {
    Draft d = {0};
    const int box = (int)(intptr_t)user;
    if (outbox_message(box)) { // an answer to an invitation, or a receipt: its words alone would tell no calendar anything, so it is not opened as a letter (707)
        const int was = event_answer_back(box);
        if (was) toast_gone(take_back, user), toast_gone(undo_it, user);
        if (!was) { ui_toast(app.ui, mail_unsend_why(), NULL, NULL, NULL); return; }
        Back *b = xcalloc(1, sizeof *b);
        b->at = now_s(), b->said = xstrdup(was == 1 ? tr("The answer was not sent. The invitation asks you again.") : tr("It was not sent."));
        once_certain(back_opens, true, 0, b);
        return;
    }
    if (!mail_unsend((int)(intptr_t)user, &d)) {
        ui_toast(app.ui, mail_unsend_why(), NULL, NULL, NULL);
        return;
    }
    d.send_at = 0;
    toast_gone(take_back, user), toast_gone(undo_it, user); // another letter's stay (540)
    Back *b = xcalloc(1, sizeof *b);
    *b = (Back){.d = d, .at = now_s(), .large = last_sent.outbox == box && last_sent.place == PLACE_LARGE, .taken_back = mail_taken_back()};
    for (int i = 0; i < saids.n; i++) saids.v[i]->back |= saids.v[i]->box == box;
    vec_push(&opening, b);
    once_certain(back_opens, true, 0, b);
}
void sent_take_back(int outbox) { take_back((void *)(intptr_t)outbox); }
static void undo_it(void *user) { // Undo says that nothing has happened. Where that is not known any more it is said first, and asked (522)
    for (int i = 0; i < outbox_count(); i++) {
        OutItem o = outbox_at(i);
        if (o.id != (int)(intptr_t)user || !o.doubt) continue;
        ui_toast(app.ui, tr("It may have arrived"), o.begun ? NULL : tr("Take back"), take_back, user);
        return;
    }
    take_back(user);
}
double sent_undoable(void) { return last_sent.outbox && now_s() < last_sent.until && act_last() == last_sent.before ? last_sent.at : 0; }
void sent_check(void) {
    for (int i = 0; i < outbox_count(); i++) if (outbox_at(i).id == last_sent.outbox) return;
    const void *user = (void *)(intptr_t)last_sent.outbox;
    last_sent.outbox = 0;
    toast_gone(take_back, user), toast_gone(undo_it, user);
}
void sent_undo(void) {
    int box = last_sent.outbox;
    undo_it((void *)(intptr_t)box);
    if (last_sent.outbox == box) last_sent.outbox = 0;
}
// Pictures that were deleted from the text do not go along
static void prune_pictures(Draft *d) {
    for (int i = d->files.n - 1; i >= 0; i--) {
        OutFile *f = &d->files.v[i];
        if (!f->cid || !*f->cid || (d->html && strstr(d->html, f->cid))) continue;
        draft_file_out(d, i);
    }
}
void send_stays(Composer *c, bool asks) { // its copy says that it was to go until the question has been seen (send_run)
    if (!c->sends) return;
    c->sends = false;
    if (asks) c->unsent = UNSENT_ASKS; else keep_write(c);
}
static void stay(Composer *c, const char *why) { // it goes nowhere: the letter stays, and says so
    c->sent_at = 0;
    send_stays(c, true);
    pass_forget(c);
    snprintf(c->seal_error, sizeof c->seal_error, "%s", why);
    c->seal_ask = c->seal_new = true;
    compose_speaks(c);
    compose_redraw(c);
}
// Between Send and the moment when it is gone the sheet can still be written on: while it is signed or encrypted, which may take seconds, and while the postmark lands.
// What goes is what stands there at the end. Else the finished message would have the words of before, and the outbox those of after (704)
static u64 goes_to(Composer *c) {
    const Draft *d = &c->d;
    u64 h = hash_bytes((int[]){d->account, d->sign, d->encrypt, d->as_attachment, d->files.n}, 5 * sizeof(int), hash_str(d->identity ? d->identity : ""));
    for (int f = 0; f < FL_N; f++) {
        const Addrs *a = field_addrs(c, f);
        for (int i = 0; i < a->n; i++) h = hash_bytes(a->v[i].email, strlen(a->v[i].email), h + (u64)f + 1);
        h = hash_bytes(c->f[f].in.p ? c->f[f].in.p : "", c->f[f].in.n, h);
    }
    for (int i = 0; i < d->files.n; i++) {
        const OutFile *f = &d->files.v[i];
        const u64 size = f->path ? f->size : 0; // one that is fetched has its true size only when it is here, and nobody has chosen another one for that (791)
        h = hash_bytes(&size, sizeof size, h * 31 + hash_str(f->name) + (f->path ? hash_str(f->path) : 0));
    }
    return h;
}
void goes_note(Composer *c) { c->goes_as = compose_state(c), c->goes_to = goes_to(c); }
static void look_again(Composer *c, double seconds);
bool send_anew(Composer *c) {
    if (goes_to(c) == c->goes_to && compose_state(c) == c->goes_as) return false;
    c->sent_at = 0;
    c->wait_files = true; // as while it waits for files: when nobody types any more (send_look)
    look_again(c, .1);
    compose_redraw(c);
    return true;
}
static void quit_now_again(void *user) { (void)user; app_quit(); }
void sent_now(Composer *c) {
    i64 now = time(NULL);
    if (c->d.sign || c->d.encrypt || files_waiting(c) || goes_to(c) != c->goes_to || letter_unread(c)) { if (send_anew(c)) return; }
    else if (compose_state(c) != c->goes_as) letter_collect(c), prune_pictures(&c->d), keep_write(c), goes_note(c);
    // Without a server and a disk it would wait in memory only, and be gone with the program. It is not called sent
    // before the disk has answered
    enum { DISK = 4 };
    bool waits = !app.demo && !mail_online();
    bool busy = waits && keep_state(c->num) == KEEP_BUSY;
    if (busy && now_s() - c->sent_since < DISK) return;
    bool nowhere = waits && keep_no_disk(c->num), soon = false; // soon: the program has just started, and the line may well be there (566), or it is there, and the server has a problem (624)
    for (int i = 0; i < account_count(); i++) soon |= account_at(i)->state == ACC_CONNECTING || account_at(i)->state == ACC_ERROR;
    if (busy && !keep_asks()) {
        stay(c, soon ? not_yet_words(c)
            : tr("There is no connection, and the disk does not answer. The letter stays open: send it later."));
        return;
    }
    if (nowhere && soon && !mail_locked() && now_s() - c->sent_since < DISK) return;
    if (nowhere || (waits && mail_locked())) {
        stay(c, soon && !mail_locked() ? not_yet_words(c)
            : tr("There is no connection, and the letter cannot be kept on this computer until there is one. It stays open: send it later."));
        return;
    }
    if (mail_too_long(&c->d)) { stay(c, tr("This letter is too long to be kept on this computer, so it was not sent. Put the long part into a file, and attach that.")); return; }
    if (c->d.send_at <= now) c->d.send_at = 0;
    double undo = cfg.undo_send;
    int box = mail_send(&c->d, c->d.send_at ? 0 : undo);
    if (!box) {
        stay(c, account_count() ? tr("This account does not send letters. Choose another sender.") : tr("There is no account to send it with. Add one, then send the letter."));
        return;
    }
    last_sent.outbox = box, last_sent.place = c->place;
    last_sent.before = act_last(), last_sent.at = now_s(), last_sent.until = last_sent.at + (c->d.send_at ? 60 : undo);
    const Addr *to = c->d.to.n ? &c->d.to.v[0] : c->d.cc.n ? &c->d.cc.v[0] : &c->d.bcc.v[0];
    char who[300], text[500];
    int more = recipients(c) - 1;
    const char *name = person_name(to->email, to->name);
    if (more > 0) snprintf(who, sizeof who, tr("%s and %d more"), name, more);
    else snprintf(who, sizeof who, "%s", name);
    if (c->d.send_at) {
        char when[80];
        time_words(when, sizeof when, c->d.send_at);
        snprintf(text, sizeof text, tr("Goes to %s %s"), who, when);
    } else {
        bool waits_here = false;
        for (int i = 0; i < outbox_count(); i++) { OutItem o = outbox_at(i); waits_here |= o.id == box && o.offline; }
        if (waits_here) snprintf(text, sizeof text, "%s", tr("Will be sent when you are online")), last_sent.until = last_sent.at + 60;
        else snprintf(text, sizeof text, tr("Sent to %s"), who);
    }
    Said *said = xcalloc(1, sizeof *said);
    *said = (Said){.box = box, .later = c->d.send_at, .undo = undo, .at = last_sent.at};
    snprintf(said->text, sizeof said->text, "%s", text);
    vec_push(&saids, said);
    if (app.ui && !app.locked && (said->later || undo > 0)) { // Undo is there from the first moment, whatever the disk does. What is said beside it changes as soon as it is known
        void *box_ = (void *)(intptr_t)box;
        if (said->later) ui_toast(app.ui, tr("The letter is on its way"), tr("Undo"), undo_it, box_); else ui_toast_for(app.ui, tr("The letter is on its way"), tr("Undo"), undo, undo_it, box_);
    }
    once_certain(sent_said, false, box, said);
    if (c->leaving == LEAVE_QUIT) loop_post(quit_now_again, NULL); // the end waited for a copy of this letter, and it has gone instead
    compose_leave(c, false);
}
static void go(Composer *c) {
    const bool same = c->approved_for == letter_state(c); // what the program gets ready in here changes nothing that was asked about
    c->checking = c->quits = false, c->ask_since = 0, c->sends = true, c->unsent = UNSENT_NOT;
    send_problems_free(c);
    files_from_text(c), files_from_raw(c);
    files_for_seal(c);
    for (int i = 0; i < c->d.files.n && !c->d.encrypt; i++) if (!c->d.files.v[i].blob && c->d.files.v[i].progress >= 1) { files_upload(c); break; }
    if (files_waiting(c)) {
        letter_collect(c);
        keep_write(c); // it was sent, for the person: whatever happens while it waits, it is somewhere (448)
        goes_note(c);
        if (same) c->approved_for = letter_state(c);
        c->wait_files = true;
        look_again(c, .1);
        compose_redraw(c);
        return;
    }
    c->wait_files = false;
    bool can = false;
    const char *where = photos_untold(c, &can);
    if (where) {
        problem(c, (Problem){.fix = can ? FIX_PLACE : FIX_NONE}, where, can ? tr("Whoever gets the letter can read that.") : tr("It may show where it was taken."));
        c->checking = true, send_stays(c, true), compose_speaks(c), compose_redraw(c);
        return;
    }
    if (parts_lost(c)) { send_stays(c, false); compose_speaks(c); compose_redraw(c); return; } // the next Send sends it so
    links_find(c, true);
    letter_only_words(c);
    letter_collect(c);
    letter_writes(c); // as the line From shows it, also when the account had not told its senders before
    prune_pictures(&c->d);
    keep_write(c); // tells sent_now whether the disk takes anything
    if (same) c->approved_for = letter_state(c);
    if (certs_left(c)) { send_looks(c); return; } // since it was asked: before anything is encrypted
    if (!seal_letter(c)) { if (c->seal_ask) send_stays(c, true); else if (!c->sealing && files_waiting(c)) { go(c); return; } compose_redraw(c); return; }
    seal_done(c);
}
void send_goes_on(Composer *c) {
    go(c);
    if (c->seal_ask) compose_speaks(c);
}
void seal_done(Composer *c) {
    c->sends = true;
    c->sent_at = c->ui ? c->ui->now : now_s();
    c->sent_since = now_s();
    look_again(c, cfg.reduce_motion || !c->ui ? 0 : .42); // .2 s for the postmark to land, a moment to see it, then the letter is gone
    compose_step_back(c); // whoever answers and archives goes on without waiting for the postmark
    compose_redraw(c);
}
static void check_and_go(Composer *c, i64 at) {
    c->check_at = at;
    c->d.send_at = at;
    if (secret_waits(c) || certs_wait(c)) { // else it would ask for keys that an ordinary answer does not need, or encrypt for whoever has stolen a key
        c->sends = true;
        if (!c->wait_look) letter_collect(c), keep_write(c);
        c->wait_files = c->wait_look = true;
        look_again(c, .1);
        compose_redraw(c);
        return;
    }
    send_check(c);
    drop_approved(c);
    if (c->problems.n) c->checking = true, c->ask_since = 0, c->ask_read = false, c->ask_seen = 0, c->ask_from = c->approved.n ? now_s() + .5 : 0, send_stays(c, true);
    else go(c);
    compose_redraw(c);
}
void send_looks(Composer *c) {
    c->cert_since = 0;
    check_and_go(c, c->check_at);
    if (c->checking) compose_speaks(c);
}
bool send_early(const Composer *c) { return now_s() - c->sent_press < .5; } // a double click, or Ctrl+Enter twice in a hurry: what has come up since nobody has read (923)
void question_end(Composer *c, UI *ui, bool *open) { // ui_modal_end; such a click beside it does not close it, nor one that was meant for something else, in the moment in which the question came up (1072)
    if (!c->ask_since) c->ask_since = now_s();
    int n;
    const Event *e = ui_events(ui, &n);
    bool click = false;
    for (int i = 0; i < n; i++) click |= e[i].type == EV_BUTTON;
    ui_modal_end(ui);
    if (!*open && click && (send_early(c) || now_s() - c->ask_since < .5)) *open = true, ui_repaint(ui);
}
void not_held(UI *ui) { // Ctrl+Enter held a little too long is still one press: it neither says "Send anyway" to a question that nobody has read, nor takes the letter back (923)
    int n;
    Event *e = ui_events(ui, &n);
    for (int i = 0; i < n; i++) if (e[i].type == EV_KEY && e[i].repeat && e[i].key == KEY_ENTER && e[i].mods & MOD_CTRL) e[i].key = KEY_NONE;
}
void send_try(Composer *c, i64 at) {
    if (c->sent_at > 0 || c->sealing) return;
    c->pressed = window_presses(), c->hushed = 0;
    const bool twice = send_early(c);
    c->sent_press = now_s();
    if (c->wait_files && twice) return;
    if (c->wait_files) { c->wait_files = c->wait_look = c->cert_waits = false; pass_forget(c); send_stays(c, false); return; } // pressed again: not yet after all
    files_again(c);
    c->cert_since = 0, c->cert_again = false; // each press waits and asks anew
    send_approved_free(c);
    check_and_go(c, at);
}

static void fix(Composer *c, UI *ui, const Problem *p) {
    switch (p->fix) {
    case FIX_ATTACH: files_pick(c, false); c->focus_next = 3; break;
    case FIX_SUBJECT: c->focus_next = 2; break;
    case FIX_TO:
        if (p->index < field_addrs(c, p->field)->n && p->stops && recipients(c)) {
            c->f[p->field].shown = true;
            c->f[p->field].sel_a = c->f[p->field].sel_b = p->index;
            ui_focus(ui, comp_id(c, p->field == FL_TO ? "to" : p->field == FL_CC ? "cc" : p->field == FL_BCC ? "bcc" : "reply"));
        } else c->focus_next = 1;
        break;
    case FIX_DOMAIN: {
        Addrs *a = field_addrs(c, p->field);
        if (p->index < a->n) { free(a->v[p->index].email); a->v[p->index].email = xstrdup(p->better); compose_touch(c); }
        break;
    }
    case FIX_KEYS: advice_take(c); c->focus_next = 3; break;
    case FIX_PLACE: photos_take_out(c); c->focus_next = 3; break;
    default: c->focus_next = 3;
    }
}
static const char *fix_name(Fix f) {
    return f == FIX_ATTACH ? tr("Attach files") : f == FIX_SUBJECT ? tr("Add a subject") : f == FIX_DOMAIN ? tr("Change it") : f == FIX_TO ? tr("Correct it") : f == FIX_KEYS ? tr("Use their keys") : f == FIX_PLACE ? tr("Remove the location") : NULL;
}
static void ask(Composer *c, UI *ui) {
    const Theme *t = ui->t;
    bool stops = false, open = true;
    const int n = c->problems.n;
    for (int i = 0; i < n; i++) stops |= c->problems.v[i].stops;
    const char *first = n == 1 && fix_name(c->problems.v[0].fix) ? fix_name(c->problems.v[0].fix) : tr("Keep writing"), *go_ = c->check_at ? tr("Schedule anyway") : tr("Send anyway");
    Choice v[] = {{comp_id(c, "ask-first"), first, BTN_PRIMARY}, {comp_id(c, "ask-send"), go_, 0}}; // the safe way is the yellow one, and what Enter does
    const int nv = stops ? 1 : 2;
    float w = MIN(MAX(440, 48 + ui_answers_width(ui, v, nv)), ui->w - 32), ah = ui_answers_height(ui, v, nv, w - 48, 36), title = ui_line(ui, 22), frame = 24 + (n > 1 ? title + 18 : 0) + 24 + ah + 4, all = 0;
    TextStyle st = ui_type(ui, T_BODY);
    float *hs = arena_alloc(&ui->frame, (size_t)n * sizeof *hs);
    for (int i = 0; i < n; i++) {
        float tw = w - 48 - 32;
        hs[i] = MAX(20, dl_paragraph(NULL, ui_type(ui, n > 1 ? T_BODY_MED : T_HEAD), rect(0, 0, tw, 0), n > 1 ? 19 : 22, 0, 0, c->problems.v[i].title, -1)) + 2 +
                dl_paragraph(NULL, st, rect(0, 0, tw, 0), 19, 0, 0, c->problems.v[i].text, -1) + 16;
        all += hs[i];
    }
    if (c->ask_tall != all) c->ask_seen = 0, c->ask_tall = all; // another width, other lines
    c->ask_read |= frame + all <= ui->h - 32;
    if (!c->ask_read) v[1].label = tr("Show the rest");
    Rect b;
    Problem *chosen = NULL;
    bool send = false, stay = false;
    if (ui_modal_begin(ui, comp_id(c, "ask"), &open, w, frame + all, &b)) {
        const bool early = now_s() < c->ask_from; // the second half of a double click is no answer
        compose_early(c, ui), not_held(ui);
        Rect r = inset(b, 24, 24);
        const char *whole = "";
        for (int i = 0; i < n; i++) whole = arena_printf(&ui->frame, "%s%s%s%s%s", whole, i ? " " : "", n > 1 ? c->problems.v[i].title : "", n > 1 ? ". " : "", c->problems.v[i].text);
        ui_access(ui, comp_id(c, "ask"), b, "dialog", n > 1 ? tr("Before you send it") : c->problems.v[0].title, whole);
        if (n > 1) { const Rect head = cut_top(&r, title); ui_text(ui, head, T_HEAD, t->text, -1, tr("Before you send it")); ui_access(ui, comp_id(c, "ask-title"), head, "heading", tr("Before you send it"), NULL); cut_top(&r, 18); }
        const Rect at = cut_bottom(&r, ah);
        const bool more = all > r.h; // than there is room for
        cut_bottom(&r, more ? 13 : 0);
        const Rect view = rect(r.x, r.y, r.w + 16, MAX(r.h, 0)); // the bar beside the words
        const Id list = comp_id(c, "ask-list");
        if (!c->ask_since) *ui_scroll_offset(ui, list) = 0;
        Scroll s = ui_scroll_begin(ui, list, view, all);
        r.y -= *s.offset, r.h = all;
        for (int i = 0; i < n; i++) {
            Problem *p = &c->problems.v[i];
            Rect row = cut_top(&r, hs[i]);
            dl_icon(ui->d, p->stops ? IC_WARNING : IC_INFO, row.x, row.y + (n > 1 ? 0 : 1), 20, p->stops ? t->danger : t->warn);
            cut_left(&row, 32);
            float th = dl_paragraph(ui->d, ui_type(ui, n > 1 ? T_BODY_MED : T_HEAD), row, n > 1 ? 19 : 22, 0, t->text, p->title, -1);
            row.y += MAX(th, 20) + 2;
            float ph = dl_paragraph(ui->d, st, row, 19, 0, t->text2, p->text, -1);
            ui_access(ui, comp_id(c, arena_printf(&ui->frame, "ask-%d", i)), row, "label", p->title, p->text);
            if (n > 1 && fix_name(p->fix)) {
                float x = row.x + text_width_l(ui->d, st, p->text, -1) + 8;
                if (ph < ui_line(ui, 22) && x + text_width_l(ui->d, st, fix_name(p->fix), -1) < row.x + row.w &&
                    ui_link(ui, comp_id(c, arena_printf(&ui->frame, "fix-%d", i)), x, row.y + ui_line(ui, 14), T_BODY, fix_name(p->fix))) chosen = p;
            }
        }
        // Each line has to have stood there, one after the other, and a whole page of them not for less than .4 s: whoever pulls the bar to the end, or lets
        // the wheel run there, has not seen what lies between
        const float down = *s.offset + view.h;
        const bool still = fabsf(*s.offset - c->ask_at) <= 300 * (float)MIN(ui->dt, .1) + .5f; // as fast as one reads, and no faster
        c->ask_at = *s.offset;
        if (*s.offset <= c->ask_seen + 1 && c->ask_seen < down) c->ask_seen = MIN(down, c->ask_seen + (still ? view.h * (float)MIN(ui->dt, .1) / .4f : 0)), ui_repaint(ui);
        ui_scroll_end(ui, &s);
        if (more) dl_rect(ui->d, rect(b.x, at.y - 13, b.w, 1), t->line, 0); // it goes on under here
        const bool read = c->ask_read;
        if (!read && c->ask_seen >= all - 16.5f) c->ask_read = true, c->ask_from = now_s() + .5, ui_repaint(ui); // the last line of the last one; under it is only air
        int said = ui_answers(ui, v, nv, at, 36);
        if (!said) {
            if (n == 1) chosen = &c->problems.v[0];
            else stay = true;
        }
        if (!stops && !early && (said == 1 || (!send_early(c) && ui_key(ui, KEY_ENTER, MOD_CTRL)))) {
            if (read) send = true;
            else ui_scroll_to(ui, list, c->ask_seen - view.h + MAX(view.h - 19, view.h / 2), view.h); // on from the last line that has stood there // one page on; the line that stood last stands first
        }
        question_end(c, ui, &open);
    }
    if (chosen) { fix(c, ui, chosen); stay = true; }
    if (send) approve(c), check_and_go(c, c->check_at);
    else if (stay || !open) {
        c->checking = false, c->ask_since = 0;
        pass_forget(c);
        if (!c->focus_next && !chosen) c->focus_next = recipients(c) ? 3 : 1;
        ui_repaint(ui);
    }
}
void send_run(Composer *c, UI *ui) {
    if (c->unsent == UNSENT_ASKS && !c->hushed && !c->quits) c->unsent = UNSENT_NOT, keep_write(c); // it stands there now
    if (c->checking && !c->hushed) ask(c, ui);
    seal_view(c, ui);
    off_view(c, ui);
    if (c->sent_at > 0) ui_repaint(ui);
}
// Waiting for files, and the postmark: the window may be closed meanwhile, the letter goes all the same
static void send_look(void *user) {
    Composer *c = of_user(user);
    if (!c) return;
    c->send_timer = 0;
    if (c->wait_files && compose_typing(c)) { look_again(c, .1); return; } // a word more: it goes along, and the next one does not land in what lies behind
    if (c->wait_files && c->wait_look) {
        const bool waits = secret_waits(c) || certs_wait(c);
        if (waits) { look_again(c, .1); return; }
        c->wait_files = c->wait_look = false;
        check_and_go(c, c->check_at);
        if (c->checking || c->seal_ask) compose_speaks(c);
    } else if (c->wait_files) {
        bool failed = false;
        for (int i = 0; i < c->d.files.n; i++) failed |= file_failed(c, i);
        if (failed) {
            c->wait_files = false;
            check_and_go(c, c->check_at); // and it says so
            if (c->checking) compose_speaks(c);
        } else if (!files_waiting(c)) { // somebody else in one of the lines, or another file: looked at as at Send (704)
            c->wait_files = false; // now or never: a question stops it, and then it waits for nothing any more (790)
            if (goes_to(c) != c->goes_to || compose_state(c) != c->goes_as || letter_nobody(c)) check_and_go(c, c->check_at); else go(c); // what was answered about the letter as it still is, is not asked again
            if (c->checking || c->seal_ask) compose_speaks(c);
        }
        else look_again(c, .1);
    } else if (c->sent_at > 0) {
        sent_now(c);
        if (!c->dead && c->sent_at > 0) look_again(c, .05);
    }
}
static void look_again(Composer *c, double seconds) {
    if (c->send_timer) loop_cancel(c->send_timer);
    c->send_timer = loop_timer(seconds, send_look, as_user(c));
}

// ── Later ───────────────────────────────────────────────────────
static void chosen_time(Composer *c, i64 t, bool remind) {
    if (!remind) { send_try(c, t); return; }
    c->d.remind_at = t;
    compose_touch(c);
}
static void month_view(Composer *c, UI *ui, Rect r) {
    const Theme *t = ui->t;
    time_t now = time(NULL);
    struct tm today;
    localtime_r(&now, &today);
    Rect head = cut_top(&r, 32);
    ui_textf(ui, rect(head.x + 8, head.y, head.w - 80, 32), T_BODY_MED, t->text, -1, "%s %d", tr_month(c->pick_m, false), c->pick_y);
    bool first_month = c->pick_y == today.tm_year + 1900 && c->pick_m == today.tm_mon;
    if (ui_icon_button(ui, comp_id(c, "month-back"), rect(head.x + head.w - 64, head.y, 32, 32), IC_CHEVRON_LEFT, tr("Previous month"), first_month ? BTN_DISABLED : 0) && !first_month)
        if (--c->pick_m < 0) c->pick_m = 11, c->pick_y--;
    if (ui_icon_button(ui, comp_id(c, "month-on"), rect(head.x + head.w - 32, head.y, 32, 32), IC_CHEVRON_RIGHT, tr("Next month"), 0))
        if (++c->pick_m > 11) c->pick_m = 0, c->pick_y++;
    struct tm one = {.tm_year = c->pick_y - 1900, .tm_mon = c->pick_m, .tm_mday = 1, .tm_hour = 12, .tm_isdst = -1};
    mktime(&one);
    struct tm end = {.tm_year = c->pick_y - 1900, .tm_mon = c->pick_m + 1, .tm_mday = 0, .tm_hour = 12, .tm_isdst = -1};
    mktime(&end);
    int lead = cfg.week_monday ? (one.tm_wday + 6) % 7 : one.tm_wday;
    float cw = r.w / 7, ch = 30;
    for (int i = 0; i < 7; i++) ui_text(ui, rect(r.x + cw * (float)i, r.y, cw, 24), T_TINY, t->text2, 0, tr_weekday((i + (cfg.week_monday ? 1 : 0)) % 7, true));
    for (int day = 1; day <= end.tm_mday; day++) {
        int cell = lead + day - 1;
        Rect k = rect(r.x + cw * (float)(cell % 7) + (cw - 30) / 2, r.y + 24 + ch * (float)(cell / 7), 30, ch);
        bool gone = first_month && day < today.tm_mday;
        i64 stamp = (i64)c->pick_y * 10000 + c->pick_m * 100 + day;
        bool on = stamp == c->pick_day;
        if (!gone) {
            Id id = ui_id(ui, "later-day-%d", day);
            Hit h = ui_hit(ui, id, k);
            ui_access(ui, id, k, "button", arena_printf(&ui->frame, "%d %s", day, tr_month(c->pick_m, false)), NULL);
            if (h.clicked) c->pick_day = stamp;
            if (on) dl_rect(ui->d, k, t->accent, 6);
            else if (h.hover) dl_rect(ui->d, k, t->hover, 6);
            if (ui_focus_visible(ui, id)) ui_focus_ring(ui, k, 6);
        }
        ui_textf(ui, k, on || (first_month && day == today.tm_mday) ? T_BODY_BOLD : T_BODY, on ? t->on_accent : gone ? with_alpha(t->text3, .6f) : t->text, 0, "%d", day);
    }
}
static bool hidden_ones(const Composer *c) { // encrypted, each of them gets a copy of their own (pgp_crypt_letters), and several cannot safely wait on a server
    const Draft *d = &c->d;
    bool any = false;
    for (int i = 0; i < d->bcc.n; i++) {
        bool open = false;
        for (int k = 0; k < d->to.n; k++) open |= str_ieq(d->to.v[k].email, d->bcc.v[i].email);
        for (int k = 0; k < d->cc.n; k++) open |= str_ieq(d->cc.v[k].email, d->bcc.v[i].email);
        any |= !open;
    }
    return any && recipients(c) > 1;
}
void later_open(Composer *c, UI *ui, Rect anchor, bool remind) {
    c->pick_remind = remind;
    c->link_at = anchor;
    ui_menu_open_rect(ui, comp_id(c, "later-menu"), anchor);
}
void later_view(Composer *c, UI *ui) {
    Id menu = comp_id(c, "later-menu"), pop = comp_id(c, "later-pick");
    i64 now = time(NULL);
    if (ui_menu_is_open(ui, menu)) {
        When w[8];
        int n = c->pick_remind ? times_remind(now, w, 8) : times_later(now, w, 8), k = 0;
        MenuItem m[14];
        for (int i = 0; i < n; i++) {
            char hint[80], clock[24];
            time_t s = (time_t)w[i].t;
            struct tm t;
            localtime_r(&s, &t);
            time_clock(clock, sizeof clock, w[i].t);
            if (w[i].t - now < 6 * 86400) snprintf(hint, sizeof hint, "%s %s", tr_weekday(t.tm_wday, true), clock);
            else snprintf(hint, sizeof hint, "%d %s", t.tm_mday, tr_month(t.tm_mon, true));
            m[k++] = (MenuItem){.label = w[i].name, .hint = arena_strndup(&ui->frame, hint, strlen(hint)), .id = 1 + i};
        }
        m[k++] = (MenuItem){0};
        m[k++] = (MenuItem){.label = tr("Another day or time"), .icon = IC_CALENDAR, .id = 50};
        if (c->pick_remind && c->d.remind_at) m[k++] = (MenuItem){.label = tr("No reminder"), .icon = IC_BELL_OFF, .id = 51};
        const Account *a = account_get(c->d.account);
        if (!c->pick_remind && outbox_count())
            m[k++] = (MenuItem){.label = tr("Letters that are waiting"), .icon = IC_CLOCK, .id = 52, .hint = arena_printf(&ui->frame, "%d", outbox_count())};
        if (!c->pick_remind && a && !a->demo && (!a->can_send_later || (c->d.encrypt && hidden_ones(c)))) m[k++] = (MenuItem){.label = tr("Fosta has to be running then"), .icon = IC_INFO, .id = 53, .disabled = true};
        int got = ui_menu(ui, menu, m, k, false);
        if (got > 0 && got <= n) chosen_time(c, w[got - 1].t, c->pick_remind);
        else if (got == 50) {
            time_t s = (time_t)(now + 86400);
            struct tm t;
            localtime_r(&s, &t);
            c->pick_y = t.tm_year + 1900, c->pick_m = t.tm_mon, c->pick_day = (i64)c->pick_y * 10000 + t.tm_mon * 100 + t.tm_mday;
            c->pick_min = 8 * 60;
            char clock[24];
            time_minutes(clock, sizeof clock, c->pick_min);
            c->pick_time.n = 0;
            buf_str(&c->pick_time, clock);
            ui_popup_open(ui, pop, c->link_at);
        } else if (got == 51) { c->d.remind_at = 0; compose_touch(c); }
        else if (got == 52) waiting_open(ui, c->link_at);
    }
    Rect b;
    if (!ui_popup_is_open(ui, pop) || !ui_popup_begin(ui, pop, 288, 8 + 236 + 8 + 36 + 26 + 8, &b)) return;
    Rect r = inset(b, 8, 8);
    month_view(c, ui, cut_top(&r, 236));
    cut_top(&r, 8);
    Rect line = cut_top(&r, 36);
    ui_text(ui, rect(line.x + 8, line.y, 40, 36), T_BODY, ui->t->text2, -1, tr("At"));
    int f = ui_field(ui, comp_id(c, "later-time"), rect(line.x + 40, line.y + 2, 84, 32), &c->pick_time, (FieldOpt){.placeholder = "8:00", .select_all_on_focus = true});
    bool good = parse_clock(c->pick_time.p, &c->pick_min);
    struct tm d = {.tm_year = (int)(c->pick_day / 10000) - 1900, .tm_mon = (int)(c->pick_day / 100 % 100), .tm_mday = (int)(c->pick_day % 100),
                   .tm_hour = c->pick_min / 60, .tm_min = c->pick_min % 60, .tm_isdst = -1};
    i64 when = mktime(&d);
    bool ok = good && when > now;
    const char *name = c->pick_remind ? tr("Remind me") : tr("Send then");
    float bw = ui_button_width(ui, IC_NONE, name, BTN_PRIMARY);
    bool go_ = ui_button(ui, comp_id(c, "later-ok"), rect(line.x + line.w - bw, line.y + 2, bw, 32), IC_NONE, name, BTN_PRIMARY | (ok ? 0 : BTN_DISABLED)) || (f & FIELD_ENTER);
    char at[80], words[160];
    time_words(at, sizeof at, when);
    snprintf(words, sizeof words, c->pick_remind ? tr("Reminds you %s") : tr("Leaves %s"), at);
    ui_text(ui, rect(line.x + 8, line.y + 38, line.w - 16, 22), T_SMALL, ok ? ui->t->text2 : ui->t->warn, -1,
            !good ? tr("Write a time like 8:30") : !ok ? tr("That time has passed") : words);
    ui_popup_end(ui);
    if (f & FIELD_ESC) ui_popup_close(ui, pop);
    if (go_ && ok) {
        ui_popup_close(ui, pop);
        chosen_time(c, when, c->pick_remind);
    }
}

// ── Letters that have not left yet ──────────────────────────────
void waiting_open(UI *ui, Rect anchor) { ui_popup_open(ui, ui_id(ui, "waiting-letters"), anchor); }
void waiting_view(UI *ui) {
    Id pop = ui_id(ui, "waiting-letters");
    if (!ui_popup_is_open(ui, pop)) return;
    int n = outbox_count();
    const Theme *t = ui->t;
    Rect b;
    if (!ui_popup_begin(ui, pop, 380, 44 + (n ? MIN((float)n * 52, 312) : 52) + 8, &b)) return;
    ui_text(ui, rect(b.x + 16, b.y + 8, b.w - 32, 32), T_BODY_MED, t->text, -1, tr("Letters that are waiting"));
    cut_top(&b, 44);
    b.h -= 8;
    if (!n) ui_text(ui, rect(b.x + 16, b.y + 4, b.w - 32, 24), T_BODY, t->text2, -1, tr("Everything has been sent."));
    Scroll sc = ui_scroll_begin(ui, ui_id(ui, "waiting-list"), b, (float)n * 52);
    int back = 0;
    for (int i = 0; i < n; i++) {
        OutItem o = outbox_at(i);
        Rect r = rect(b.x + 6, b.y - *sc.offset + (float)i * 52, b.w - 12, 52);
        char when[80], line[300];
        time_words(when, sizeof when, o.when);
        const char *state = o.state == 2 ? o.error ? o.error : tr("Could not be sent") : o.state == 1 ? o.offline ? tr("Waits for the connection") : tr("On its way") : o.state == 3 ? when : tr("Leaves in a moment");
        snprintf(line, sizeof line, "%s, %s", o.to ? o.to : "", state);
        const char *action = !o.again ? tr("Take back") : o.doubt ? tr("Send again") : tr("Try again");
        float bw = (o.state == 1 && !o.offline) || (o.begun && !o.again) || o.rests ? 0 : ui_button_width(ui, IC_NONE, action, BTN_SMALL);
        float bew = o.doubt && !o.rests ? ui_button_width(ui, IC_NONE, tr("Let it be"), BTN_SMALL) + 6 : 0; // sent once more it could come twice: so that comes first
        if (bew > 0 && ui_button(ui, ui_id(ui, "waiting-be-%d", o.id), rect(r.x + r.w - bw - bew - 6, r.y + 12, bew - 6, 28), IC_NONE, tr("Let it be"), BTN_SMALL)) { outbox_let_be(o.id); break; }
        if (bew > 0) r.w -= bew;
        ui_text(ui, rect(r.x + 10, r.y + 8, r.w - bw - 28, 18), T_BODY_MED, t->text, -1, o.subject && *o.subject ? o.subject : tr("No subject"));
        ui_text(ui, rect(r.x + 10, r.y + 26, r.w - bw - 28, 18), T_SMALL, o.state == 2 ? t->danger : t->text2, -1, line);
        if (bw > 0 && ui_button(ui, ui_id(ui, "waiting-%d", o.id), rect(r.x + r.w + bew - bw - 6, r.y + 12, bw, 28), IC_NONE, action, BTN_SMALL)) {
            if (o.again) outbox_retry(o.id);
            else back = o.id;
        }
    }
    ui_scroll_end(ui, &sc);
    ui_popup_end(ui);
    if (back) { ui_popup_close(ui, pop); take_back((void *)(intptr_t)back); }
}
