// What a letter consists of: the text, the signature and the quotation, kept
// apart while writing and put together for sending. Plain text and back,
// variables, completion under the caret, templates, spelling.
#include "app/compose.h"
#include "base/loop.h"
#include "pim/mime_code.h"
#include "pim/pim.h"
#include <math.h>
#include <pthread.h>
#include <time.h>

// ── From HTML to text ───────────────────────────────────────────
// Every save asks for it, and it hardly ever changes. Kept also when it is only the rough one: what hangs once may hang every time
static bool long_one(const char *html) { return html && strlen(html) >= QUOTE_LONG; }
static u64 words_key(const char *html, bool lines) { return hash_bytes(html, strlen(html), lines ? 3 : 2); }
static const char *quote_words(Composer *c, const char *html, bool lines) {
    u64 key = words_key(html, lines);
    if (!c->quote_text || c->quote_text_of != key) {
        free(c->quote_text);
        const double lost = letter_lost;
        if (c->quote_busy || (long_one(html) && raw_packed(html))) letter_lost = INFINITY; // the rough ones for now: the window waits for no box
        c->quote_text = lines ? quote_to_text(html) : to_text(html);
        letter_lost = lost;
        c->quote_text_of = key;
    }
    return c->quote_text;
}
// As it may stand in our letter: the same bytes when it is closed, else cleaned. quote_raw stays as it came
static u64 seal_key(const char *raw) { return hash_bytes(raw, strlen(raw), 5); }
static const char *quote_sealed(Composer *c) {
    u64 key = seal_key(c->quote_raw);
    const bool later = long_one(c->quote_raw) && raw_packed(c->quote_raw); // a thread cleans it, never the window: letter_quote
    if (!c->quote_seal || c->quote_seal_of != key || (c->quote_rough && !later && now_s() >= letter_lost)) {
        const bool was_rough = c->quote_rough && c->quote_seal;
        free(c->quote_seal);
        c->quote_rough = false;
        const double lost = letter_lost;
        if (later) letter_lost = INFINITY;
        c->quote_seal = letter_seal_quote(c->quote_raw, &c->quote_rough);
        letter_lost = lost;
        c->quote_seal_of = key;
        if (was_rough && !c->quote_rough && c->quote && !c->redirect && editor_version(c->quote) == c->quote_ver) { // it lies open since before it was clean: what one sees is what goes
            char *whole = raw_open(c->quote_seal);
            letter_looks(c->quote, whole, (int)strlen(whole));
            free(whole);
            c->quote_ver = editor_version(c->quote);
            files_images(c);
        }
    }
    return c->quote_seal;
}

// ── A long quotation ────────────────────────────────────────────
// The letter to be written is there at once, and what it quotes is packed (400): whole, and good for being kept, saved and sent, for whoever sends
// it cleans it first. Meanwhile a thread does that, and reads its words, so that a save has nothing to wait for either (458)
typedef struct { int num; u64 of, now, seal_of, words_of; char *html, *text, *seal, *words; bool redirect, packed, ok; } Quoted; // of, now: quote_key before and after
static u64 quote_key(const char *raw, bool redirect) { return hash_bytes(raw, strlen(raw), redirect ? 11 : 9); }
static void quoted_free(Quoted *q) {
    char *all[] = {q->html, q->text, q->seal, q->words};
    for (int i = 0; i < COUNT(all); i++) if (all[i]) explicit_bzero(all[i], strlen(all[i])), free(all[i]); // the letter may have to be encrypted
    free(q);
}
static void quote_done(void *user) {
    Quoted *q = user;
    Composer *c = compose_by_num(q->num);
    if (c && c->quote_busy && c->quote_job == q->of) {
        c->quote_busy = false;
        const bool same = !c->dead && !c->d.plain && !c->quote_gone && c->quote_raw && quote_key(c->quote_raw, c->redirect) == q->of; // else it is another one by now
        if (same && (c->sealing || c->sent_at > 0)) c->quote_job = 0; // on its way already, with what it had
        else if (same && !q->ok) c->quote_job = 0; // the box hung: as in 400, it is tried again before it goes to anybody
        else if (same) {
            char *was = c->quote_raw;
            c->quote_raw = q->html, q->html = was;
            c->quote_job = q->now;
            if (q->seal) {
                free(c->quote_seal);
                c->quote_seal = q->seal, q->seal = NULL;
                c->quote_seal_of = q->seal_of, c->quote_rough = false;
            }
            free(c->quote_text);
            c->quote_text = q->words, q->words = NULL;
            c->quote_text_of = q->words_of;
            if (q->packed && (c->touched || c->saved_once)) c->dirty = true, compose_save_soon(c); // what was saved is as good, but only to us
        }
        compose_redraw(c);
    }
    quoted_free(q);
}
static void *quote_thread(void *user) {
    Quoted *q = user;
    bool rough = false;
    q->ok = !q->packed || quote_clean(&q->html, q->text);
    if (q->ok && !q->redirect) q->seal = letter_seal_quote(q->html, &rough), q->ok = !rough;
    if (q->ok) { // all that a save asks for, and by what it is found
        const char *whole = q->redirect ? q->html : q->seal;
        q->words = q->redirect ? to_text(whole) : quote_to_text(whole);
        q->now = quote_key(q->html, q->redirect), q->seal_of = seal_key(q->html), q->words_of = words_key(whole, !q->redirect);
    }
    loop_post(quote_done, q);
    return NULL;
}
void letter_quote(Composer *c) { // cheap when there is nothing to do
    if (c->d.plain || c->quote_gone || c->quote_busy || !long_one(c->quote_raw) || quote_key(c->quote_raw, c->redirect) == c->quote_job) return;
    const Email *e = email_get(c->d.forward_email > 0 ? c->d.forward_email : c->d.reply_to_email);
    Quoted *q = xcalloc(1, sizeof *q);
    *q = (Quoted){.num = c->num, .of = quote_key(c->quote_raw, c->redirect), .html = xstrdup(c->quote_raw), .redirect = c->redirect, .packed = !c->redirect && raw_packed(c->quote_raw)};
    q->text = q->packed && e && e->text ? xstrdup(e->text) : NULL;
    pthread_t t;
    if (pthread_create(&t, NULL, quote_thread, q)) { quoted_free(q); return; }
    pthread_detach(t);
    c->quote_job = q->of, c->quote_busy = true, c->quote_since = now_s();
}
static bool quote_coming(const Composer *c) { // Send and closing wait for it, but not for a box that hangs: then it goes on as it is
    enum { PATIENCE = 3 };
    return c->quote_busy && now_s() - c->quote_since < PATIENCE;
}

// ── The draft into the editors, and back ────────────────────────
Identity *letter_identity(Composer *c) {
    Account *a = account_get(c->d.account);
    if (!a) a = account_count() ? account_at(0) : NULL;
    if (!a || !a->identities.n) return NULL;
    Identity *me = draft_sender(&c->d);
    if (me && !str_eq(me->id, c->d.identity)) free(c->d.identity), c->d.identity = xstrdup(me->id); // the server has named one that was made here
    return me ? me : &a->identities.v[0];
}
// Somebody was chosen who is not among ours any more. The first one stands in for looks only: until the person has chosen, nothing goes out (653)
bool letter_nobody(const Composer *c) {
    const Account *a = account_get(c->d.account);
    return a && a->identities.n && ((c->d.identity && *c->d.identity) || (c->d.from && *c->d.from)) && !draft_sender(&c->d);
}
static void answers_of(const Identity *me, Addrs *out) {
    for (int i = 0; me && i < me->reply_to.n; i++) if (!str_ieq(me->reply_to.v[i].email, me->email)) addr_add(out, me->reply_to.v[i].name, me->reply_to.v[i].email);
}
void letter_answers_known(Composer *c) { // it was kept: when that line says just what the sender has set, he has brought it, and it goes with him (924)
    const Identity *me = letter_nobody(c) ? NULL : letter_identity(c);
    Addrs his = {0};
    bool same = me && c->d.reply_to.n;
    answers_of(me, &his);
    same &= his.n == c->d.reply_to.n;
    for (int i = 0; same && i < his.n; i++) same = str_ieq(his.v[i].email, c->d.reply_to.v[i].email);
    addrs_free(&his);
    if (!same) return;
    Buf b = {0};
    addrs_format(&c->d.reply_to, false, &b);
    free(c->answers_to);
    c->answers_to = b.p;
}
// Where the answers go is a line of the letter that one can see. What the sender has set for it on the server comes and goes with him; what the person wrote stays (661)
void letter_answers_to(Composer *c) {
    Buf b = {0};
    addrs_format(&c->d.reply_to, false, &b);
    const bool theirs = c->answers_to ? str_eq(b.p, c->answers_to) : !c->d.reply_to.n;
    buf_free(&b);
    if (!theirs) return;
    const Identity *me = letter_nobody(c) ? NULL : letter_identity(c);
    addrs_free(&c->d.reply_to);
    answers_of(me, &c->d.reply_to);
    addrs_format(&c->d.reply_to, false, &b);
    free(c->answers_to);
    c->answers_to = b.p;
    c->f[FL_REPLY].shown = c->d.reply_to.n > 0;
}
void letter_writes(Composer *c) { // the sender as he is now: by his address he is found again
    const Identity *me = letter_nobody(c) ? NULL : letter_identity(c);
    if (!me) return;
    free(c->d.identity), free(c->d.from);
    c->d.identity = xstrdup(me->id ? me->id : ""), c->d.from = xstrdup(me->email);
}
static bool spell_ready;
static bool word_ok(const char *w, int n, void *user) {
    (void)user;
    for (int i = 0; i < n; i++) if ((w[i] >= '0' && w[i] <= '9') || w[i] == '@' || w[i] == '/' || w[i] == '_') return true;
    return spell_ok(w, n);
}
static Editor *new_editor(bool rich) {
    Editor *e = editor_new(rich);
    if (rich && cfg.markdown) editor_set_markdown(e, true);
    return e;
}
static void spell_apply(Composer *c) {
    if (spell_ready && cfg.spell && c->ed) editor_set_spell(c->ed, word_ok, NULL);
}
// False: its looks, links and pictures could not be read, only the words are in the editor
static bool set_html(Editor *e, const char *html, int n) {
    return editor_set_html(e, html, n);
}
bool (*letter_looks)(Editor *e, const char *html, int n) = set_html;
// Returns it as it came, but cleaned (compose_split.c): so it is saved and sent until somebody changes the words. The editor does not know everything that other
// programs write, and who corrects a subject has not asked for another look of the letter (756). NULL: what the editor makes of it is all there is
// unread: neither the one nor the other for now. It is kept to the byte, and cleaned as soon as it is asked for again: a slow moment is no reason to rewrite a letter
static char *fill(Editor *e, bool plain, const char *s, bool *rough, bool *unread_) {
    *rough = *unread_ = false;
    if (plain) { editor_set_text(e, s, (int)strlen(s)); return NULL; }
    char *kept = letter_kept(s, unread_);
    if (kept) s = kept; // what one sees is what goes: the editor would show words that were hidden, or leave them in the text part
    *rough = !letter_looks(e, s, (int)strlen(s));
    return kept || (!*rough && !*unread_) ? kept : xstrdup(s);
}
bool parts_coming(const Composer *c) { return editor_part_coming(c->ed) || editor_part_coming(c->sig) || (c->quote && editor_part_coming(c->quote)) || quote_coming(c); }
bool parts_lost(Composer *c) {
    const bool ed = editor_part_lost(c->ed), sig = editor_part_lost(c->sig), quote = c->quote && editor_part_lost(c->quote), lost = ed || sig || quote; // each is asked: it says so once
    UI *ui = c->ui ? c->ui : app.ui;
    if (lost && ui) ui_toast(ui, tr("Only the words were put in. The formatting and the pictures are missing."), NULL, NULL, NULL);
    return lost;
}
static bool body_as_it_came(const Composer *c) { return c->body_raw && editor_version(c->ed) == c->body_ver; }
bool letter_as_it_came(const Composer *c, Editor *e) { // nobody has changed it, and it goes out so
    return e == c->ed ? body_as_it_came(c) : e == c->sig ? c->sig_raw && editor_version(e) == c->sig_ver : editor_version(e) == c->quote_ver;
}
bool letter_rough(const Composer *c) { return c->body_rough && body_as_it_came(c); }
static void set_str(char **to, char *s) { free(*to); *to = s; }
static char *unread(const Composer *c, bool sig) { // it could not be cleaned when it came
    Editor *e = sig ? c->sig : c->ed;
    return !c->d.plain && (sig ? c->sig_unread : c->body_unread) && letter_as_it_came(c, e) ? xstrdup(sig ? c->sig_raw : c->body_raw) : NULL;
}
char *letter_unread_part(const Composer *c, bool sig) { return sig && c->sig_own ? NULL : unread(c, sig); }
bool letter_unread(const Composer *c) {
    char *body = letter_unread_part(c, false), *sig = letter_unread_part(c, true);
    const bool any = body || sig;
    free(body), free(sig);
    return any;
}
void letter_cleaned(Composer *c, bool sig, const char *was, char *html) {
    char *now = unread(c, sig);
    if (now && str_eq(now, was)) { // else it has been written in by now
        Editor *e = sig ? c->sig : c->ed;
        if (!sig) c->body_rough = false;
        *(sig ? &c->sig_unread : &c->body_unread) = false;
        if (strcmp(html, was)) { // what one sees is what goes: words that a style had hidden stand there until now
            int from, to;
            editor_selection(e, &from, &to);
            letter_looks(e, html, (int)strlen(html));
            editor_select(e, from, to);
            *(sig ? &c->sig_ver : &c->body_ver) = editor_version(e);
            files_images(c);
        }
        set_str(sig ? &c->sig_raw : &c->body_raw, html), html = NULL;
    }
    free(now), free(html);
}
void letter_only_words(Composer *c) { // "Remove them and edit" was pressed, and now it is to go: so be it
    if (editor_only_words(c->ed)) set_str(&c->body_raw, NULL), c->body_rough = c->body_unread = false;
    if (editor_only_words(c->sig)) set_str(&c->sig_raw, NULL), c->sig_unread = false;
}
static void part_clean(Composer *c, bool sig) {
    char *was = unread(c, sig), *kept = was ? letter_kept(was, &(bool){0}) : NULL; // perhaps now
    if (kept) letter_cleaned(c, sig, was, kept);
    free(was);
}
static void part_html(Composer *c, bool sig, Buf *out) {
    part_clean(c, sig);
    Editor *e = sig ? c->sig : c->ed;
    if (sig ? c->sig_raw && editor_version(e) == c->sig_ver : body_as_it_came(c)) buf_str(out, sig ? c->sig_raw : c->body_raw);
    else editor_html(e, out);
}
static void body_html(Composer *c, Buf *out) { part_html(c, false, out); }
static void sig_html(Composer *c, Buf *out) { part_html(c, true, out); }
bool quote_edited(Composer *c) { return c->quote && editor_version(c->quote) != c->quote_ver; }

static void put_parts(Composer *c, char *body, char *sig, char *quote) {
    bool plain = c->d.plain, rough;
    if (c->ed) editor_free(c->ed);
    if (c->sig) editor_free(c->sig);
    if (c->quote) editor_free(c->quote);
    c->last = NULL; // a new one may lie where another has lain
    c->ed = new_editor(!plain);
    c->sig = new_editor(!plain);
    c->quote = NULL;
    c->quote_open = false;
    set_str(&c->body_raw, fill(c->ed, plain, body, &c->body_rough, &c->body_unread));
    c->body_ver = editor_version(c->ed);
    set_str(&c->sig_raw, fill(c->sig, plain, sig ? sig : "", &rough, &c->sig_unread));
    c->sig_own = false;
    c->sig_ver = editor_version(c->sig);
    free(c->quote_raw);
    c->quote_raw = quote;
    c->quote_gone = !*quote;
    free(body), free(sig);
    spell_apply(c);
    letter_quote(c);
}
void letter_load(Composer *c) {
    char *body, *sig, *quote;
    Draft *d = &c->d;
    c->redirect = d->redirect && !d->as_attachment && (d->html || d->text);
    if (c->redirect) {
        d->plain = !d->html;
        body = xstrdup(""), sig = xstrdup(""), quote = xstrdup(d->html ? d->html : d->text);
    } else if (d->plain) letter_split_text(d->text, &body, &sig, &quote);
    else if (d->html) letter_split(d->html, &body, &sig, &quote);
    else { // written as text by somebody else: a mailto link, an older draft
        char *b, *q;
        letter_split_text(d->text, &b, &sig, &q);
        Buf h = {0}, s = {0};
        lines_to_html(b, &h);
        if (sig) { lines_to_html(sig, &s); free(sig); sig = s.p; }
        quote = *q ? quote_to_html(q) : xstrdup("");
        free(b), free(q);
        body = h.p;
    }
    // A letter nobody has touched gets the signature of its identity
    bool fresh = !sig && !d->draft_email && !(d->mark && *d->mark); // one from the disk or the outbox in plain text says nothing about it when it has none (921)
    if (letter_is_blank_html(body) && !d->plain) { free(body); body = xstrdup(""); }
    put_parts(c, body, sig, quote);
    free(c->sig_of);
    c->sig_of = NULL;
    if (fresh) letter_signature(c);
    else {
        Identity *me = letter_identity(c);
        c->sig_of = xstrdup(me && me->id ? me->id : "");
    }
    files_images(c);
    // What stands there already is gone on with, not written in front of
    Buf words = {0};
    editor_text(c->ed, &words);
    while (words.n && words.p[words.n - 1] == '\n') words.n--;
    editor_select(c->ed, (int)words.n, (int)words.n);
    buf_free(&words);
}
void letter_signature(Composer *c) {
    Identity *me = letter_identity(c);
    const char *id = me && me->id ? me->id : "";
    if (c->sig_of && str_eq(c->sig_of, id)) return;
    bool edited = editor_version(c->sig) != c->sig_ver;
    free(c->sig_of);
    c->sig_of = xstrdup(id);
    if (c->redirect) return; // it goes on as it came, whoever sends it (1004)
    if (edited && !editor_empty(c->sig)) return; // the writer's own words stay
    const char *html = me && me->signature_html ? me->signature_html : "";
    bool rough;
    if (letter_is_blank_html(html)) html = "";
    if (c->d.plain) {
        char *t = to_text(html);
        set_str(&c->sig_raw, fill(c->sig, true, t, &rough, &c->sig_unread));
        free(t);
    } else set_str(&c->sig_raw, fill(c->sig, false, html, &rough, &c->sig_unread));
    c->sig_ver = editor_version(c->sig);
    c->sig_own = true;
}
bool letter_answered(Composer *c) { // own words stand between the lines of the quotation, or below it, as many programs write an answer
    return !c->quote_gone && !c->redirect && quote_answered(c->d.plain ? c->quote_raw : quote_words(c, quote_sealed(c), true));
}
void letter_unfold(Composer *c) {
    if (c->quote_open || c->quote_gone) return;
    if (!c->quote) {
        c->quote = new_editor(!c->d.plain);
        char *whole = c->d.plain ? xstrdup(c->quote_raw) : raw_open(c->redirect ? c->quote_raw : quote_sealed(c)); // as it goes. Packed since the box hung: the editor shows its words until it can be read
        if (!c->d.plain && long_one(whole)) editor_set_html_late(c->quote, whole, -1); // the letter is to be there at once
        else if (c->d.plain) editor_set_text(c->quote, whole, (int)strlen(whole));
        else letter_looks(c->quote, whole, (int)strlen(whole));
        free(whole);
        c->quote_ver = editor_version(c->quote);
        files_images(c);
    }
    c->quote_open = true;
}

// Gmail writes the line "-- " itself, at the end of the letter, and Thunderbird at the beginning of the signature: in the text it stands there once (929)
static size_t dashes(const char *s, size_t n) { // how long the line is, or 0 when it says something else
    size_t i = 2;
    if (n < 2 || memcmp(s, "--", 2)) return 0;
    while (i < n && (s[i] == ' ' || !memcmp(s + i, "\xC2\xA0", MIN(n - i, 2)))) i += s[i] == ' ' ? 1 : 2;
    return i >= n || s[i] == '\n' ? MIN(i, n) : 0;
}
static void dashes_off(Buf *body, Buf *sig) { // both end with 0
    const char *last = body->n ? memrchr(body->p, '\n', body->n) : NULL;
    const size_t at = last ? (size_t)(last + 1 - body->p) : 0, n = dashes(sig->p, sig->n);
    if (dashes(body->p + at, body->n - at)) {
        body->n = at;
        while (body->n && body->p[body->n - 1] == '\n') body->n--;
        body->p[body->n] = 0;
    }
    const size_t off = n + (n && n < sig->n);
    memmove(sig->p, sig->p + off, sig->n - off + 1), sig->n -= off;
}
void letter_collect(Composer *c) {
    Draft *d = &c->d;
    set_str(&d->subject, xstrdup(c->subject.p ? c->subject.p : ""));
    Buf text = {0}, html = {0}, part = {0};
    buf_str(&text, "");
    part_clean(c, false), part_clean(c, true); // before the words are taken: what a style had hidden is none of them
    if (!d->plain && !c->quote_gone && !c->redirect) quote_sealed(c);
    void (*text_of)(Editor *, Buf *) = d->plain ? editor_text : editor_plain;
    text_of(c->ed, &text);
    while (text.n && text.p[text.n - 1] == '\n') text.p[--text.n] = 0;
    bool has_sig = !editor_empty(c->sig), has_quote = !c->quote_gone;
    Buf says = {0};
    buf_str(&says, "");
    if (has_sig) text_of(c->sig, &says);
    if (has_sig && !d->plain) dashes_off(&text, &says);
    const size_t own_end = text.n;
    if (has_sig) buf_str(&text, "\n\n-- \n"), buf_str(&text, says.p);
    buf_free(&says);
    const size_t sig_end = text.n;
    if (c->redirect && !text.n && !has_sig && !quote_edited(c)) { // untouched, to the letter
        if (d->plain) buf_str(&text, c->quote_raw);
        else {
            buf_str(&html, c->quote_raw);
            buf_str(&text, quote_words(c, c->quote_raw, false));
        }
        set_str(&d->html, d->plain ? NULL : html.p);
    } else if (d->plain) {
        if (has_quote) {
            buf_str(&text, "\n\n");
            if (c->quote && quote_edited(c)) {
                Buf q = {0};
                buf_str(&q, "");
                editor_text(c->quote, &q);
                q.p = c->redirect ? q.p : quote_sure_own(q.p, c->quote_raw); // somebody may have taken its signs away
                buf_str(&text, q.p);
                free(q.p);
            }
            else buf_str(&text, c->quote_raw);
        }
        set_str(&d->html, NULL);
    } else {
        Buf own = {0}, sig = {0};
        buf_str(&own, ""), buf_str(&sig, "");
        body_html(c, &own);
        if (has_sig) sig_html(c, &sig);
        if (has_quote && c->quote && quote_edited(c)) {
            Buf q = {0};
            editor_html(c->quote, &q);
            char *whole = letter_seal_quote(q.p ? q.p : "", NULL);
            buf_str(&part, whole);
            free(whole), buf_free(&q);
        } else if (has_quote) letter_quote(c), buf_str(&part, quote_sealed(c));
        letter_join(own.p, sig.p, NULL, &html);
        if (has_quote) buf_str(&html, part.p); // sealed already
        buf_free(&own), buf_free(&sig);
        if (has_quote) {
            buf_str(&text, "\n\n");
            buf_str(&text, quote_words(c, part.p, true));
        }
        set_str(&d->html, html.p ? html.p : xstrdup(""));
    }
    buf_free(&part);
    if (has_sig && has_quote && !c->redirect && text.n > sig_end + 2 && quote_answered(text.p + sig_end + 2)) { // the signature goes behind it
        char *sig = xstrndup(text.p + own_end, sig_end - own_end);
        memmove(text.p + own_end, text.p + sig_end, text.n - sig_end + 1);
        text.n -= sig_end - own_end;
        while (text.n && text.p[text.n - 1] == '\n') text.p[--text.n] = 0;
        buf_str(&text, sig);
        free(sig);
    }
    set_str(&d->text, text.p);
}
void letter_unquoted(Composer *c) {
    c->quote_gone = true;
    letter_collect(c);
    for (int i = c->d.files.n; i-- > 0;) {
        const char *cid = c->d.files.v[i].cid;
        if (cid && *cid && c->quote_raw && strstr(c->quote_raw, cid) && !(c->d.html && strstr(c->d.html, cid))) file_remove(c, i);
    }
}

// ── Plain text and back ─────────────────────────────────────────
bool letter_has_format(Composer *c) {
    if (c->d.plain) return false;
    if (!c->quote_gone && (c->redirect || c->d.forward_email)) return true; // what is passed on is the letter, and has its looks as well (922)
    for (int i = 0; i < c->d.files.n && !c->d.reply_to_email; i++) if (c->d.files.v[i].cid && *c->d.files.v[i].cid) return true; // the same after it has been closed: its pictures would be left out
    Buf b = {0};
    buf_str(&b, "");
    body_html(c, &b);
    bool found = html_has_format(b.p, b.n);
    buf_free(&b);
    return found;
}
// The caret stands after the same words in both kinds of text; only the spaces between them differ
static int words_before(Editor *e, int at) {
    Buf t = {0};
    int n = 0;
    editor_text(e, &t);
    for (int i = 0; i < at && i < (int)t.n; i++) n += (u8)t.p[i] > ' ';
    buf_free(&t);
    return n;
}
static int after_words(Editor *e, int n) {
    Buf t = {0};
    int i = 0;
    editor_text(e, &t);
    for (; n > 0 && i < (int)t.n; i++) n -= (u8)t.p[i] > ' ';
    buf_free(&t);
    return i;
}
void letter_plain(Composer *c, bool plain) {
    if (c->d.plain == plain) return;
    int from, to;
    editor_selection(c->ed, &from, &to);
    int words = words_before(c->ed, to);
    letter_collect(c);
    Draft *d = &c->d;
    if (plain) {
        char *body, *sig, *quote, *b, *q;
        set_str(&c->rich_html, xstrdup(d->html));
        if (c->redirect) body = xstrdup(""), sig = NULL, quote = xstrdup(d->html); // all of it is the other person's, whatever stands in it
        else letter_split(d->html, &body, &sig, &quote);
        b = to_text(body), q = c->redirect ? to_text(quote) : *quote ? quote_to_text(quote) : xstrdup("");
        if (!c->redirect && quote_edited(c)) {
            char *was = quote_to_text(c->quote_raw);
            q = quote_sure_own(q, was);
            free(was);
        } else if (!c->redirect) q = quote_sure(q);
        char *s = to_text(sig ? sig : "");
        if (*s) {
            Buf own = {.p = b, .n = strlen(b)}, his = {.p = s, .n = strlen(s)};
            dashes_off(&own, &his);
        }
        free(body), free(sig), free(quote);
        d->plain = true;
        put_parts(c, b, s, q);
        letter_collect(c);
        set_str(&c->rich_text, xstrdup(d->text));
    } else {
        // Nothing was changed meanwhile: the formatting comes back
        bool same = c->rich_html && c->rich_text && str_eq(d->text, c->rich_text);
        char *body, *sig, *quote;
        d->plain = false;
        if (c->redirect) {
            body = xstrdup(""), sig = xstrdup("");
            Buf h = {0};
            if (!same) lines_to_html(d->text ? d->text : "", &h);
            quote = same ? xstrdup(c->rich_html) : h.p ? h.p : xstrdup("");
        } else if (same) letter_split(c->rich_html, &body, &sig, &quote);
        else {
            char *b, *s, *q;
            letter_split_text(d->text, &b, &s, &q);
            Buf h = {0}, g = {0};
            lines_to_html(b, &h);
            lines_to_html(s ? s : "", &g);
            body = h.p, sig = g.p, quote = *q ? quote_to_html(q) : xstrdup("");
            free(b), free(s), free(q);
        }
        put_parts(c, body, sig, quote);
        files_images(c);
    }
    if (c->redirect) letter_unfold(c); // it is not folded: what is passed on is the letter itself
    int at = after_words(c->ed, words);
    editor_select(c->ed, at, at);
    c->focus_next = 3;
    compose_touch(c);
}

// ── {first name} and friends ────────────────────────────────────
static void first_word(const char *s, Buf *out, bool html) {
    int n = (int)strcspn(s, " ");
    if (html) html_escape(out, s, n);
    else buf_add(out, s, (size_t)n);
}
char *fill_variables(const char *html, const Addr *to, const Identity *me) {
    Buf b = {0};
    buf_str(&b, "");
    const char *name = to ? person_name(to->email, to->name) : NULL;
    if (name && strchr(name, '@')) name = NULL; // only an address is known
    for (const char *p = html; *p;) {
        const char *open = strchrnul(p, '{'), *close = *open ? strchr(open, '}') : NULL;
        buf_add(&b, p, (size_t)(open - p));
        p = open;
        if (!*open) break;
        if (!close || close - open > 24) { buf_ch(&b, *p++); continue; }
        char key[32];
        snprintf(key, sizeof key, "%.*s", (int)(close - open - 1), open + 1);
        size_t before = b.n;
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        char s[64] = "";
        if (str_ieq(key, "first name")) { if (name) first_word(name, &b, true); }
        else if (str_ieq(key, "last name")) { const char *l = name ? strrchr(name, ' ') : NULL; if (l) html_escape(&b, l + 1, -1); }
        else if (str_ieq(key, "name")) { if (name) html_escape(&b, name, -1); }
        else if (str_ieq(key, "email")) { if (to && to->email) html_escape(&b, to->email, -1); }
        else if (str_ieq(key, "my name")) { if (me && me->name) html_escape(&b, me->name, -1); }
        else if (str_ieq(key, "my first name")) { if (me && me->name) first_word(me->name, &b, true); }
        else if (str_ieq(key, "date")) strftime(s, sizeof s, "%-d %B %Y", &tm);
        else if (str_ieq(key, "day")) strftime(s, sizeof s, "%A", &tm);
        buf_str(&b, s);
        if (b.n == before) buf_add(&b, open, (size_t)(close + 1 - open)); // unknown: it stays, and sending asks about it
        p = close + 1;
    }
    return b.p;
}

// ── ":smile" and ";name" ────────────────────────────────────────
static void replace_word(Composer *c, const char *word, const char *text, const char *html) {
    int from, to;
    editor_selection(c->ed, &from, &to);
    editor_select(c->ed, MAX(0, to - (int)strlen(word)), to);
    if (html) editor_insert_html(c->ed, html, (int)strlen(html));
    else editor_insert_text(c->ed, text, (int)strlen(text));
    c->completing = CMP_NONE;
    c->cmp_off[0] = 0;
    c->scroll_caret = true;
    compose_touch(c);
}
static const Addr *first_to(Composer *c) { return c->d.to.n ? &c->d.to.v[0] : NULL; }
static void use_template(Composer *c, const Template *t, const char *word) {
    Identity *me = letter_identity(c);
    char *html = fill_variables(t->html ? t->html : "", first_to(c), me);
    if (t->subject && *t->subject && !c->subject.n) {
        char *s = fill_variables(t->subject, first_to(c), me);
        buf_str(&c->subject, s);
        free(s);
    }
    char *text = c->d.plain ? to_text(html) : NULL;
    if (word) replace_word(c, word, text, text ? NULL : html);
    else if (text) editor_insert_text(c->ed, text, (int)strlen(text));
    else editor_insert_html(c->ed, html, (int)strlen(html));
    free(text), free(html);
    compose_touch(c);
}
static void template_line(const Template *t, char *out, int n) { // for every frame: by the quick scan, and only the beginning
    Buf b = {0};
    int len = t->html ? (int)strlen(t->html) : 0;
    if (len > 4000) len = utf8_prev(t->html, 4000);
    html_words(t->html ? t->html : "", (size_t)len, &b);
    int k = 0;
    const char *p = b.p;
    for (; *p && k < n - 1; p++) {
        char ch = *p == '\n' ? ' ' : *p;
        if (ch == ' ' && k && out[k - 1] == ' ') continue;
        out[k++] = ch;
    }
    out[k] = 0;
    if (*p && k) out[utf8_prev(out, k)] = 0; // it may have been cut inside a character
    buf_free(&b);
}

// The editor's word ends at a sign; ":tada:" has one at both ends. Its length when there is a name between two colons
static int name_before(Editor *e, char *out, int max) {
    Buf b = {0};
    editor_text(e, &b);
    int from, to, n = 1;
    editor_selection(e, &from, &to);
    if (from == to && to <= (int)b.n) {
        int a = to - 2;
        for (; a > 0 && to - a < max - 1; a--) {
            char ch = b.p[a];
            if (!(ch == '_' || ch == '+' || ch == '-' || (ch >= '0' && ch <= '9') || ((ch | 32) >= 'a' && (ch | 32) <= 'z'))) break;
        }
        if (a >= 0 && b.p[a] == ':' && to - a > 3) { n = to - a; snprintf(out, (size_t)max, "%.*s", n, b.p + a); }
    }
    buf_free(&b);
    return n;
}
static void complete_close(Composer *c, UI *ui, const char *word) { // for this word; the next one may ask again
    snprintf(c->cmp_off, sizeof c->cmp_off, "%s", word);
    c->completing = CMP_NONE;
    ui_popup_close(ui, comp_id(c, "complete"));
    ui_repaint(ui);
}
void complete_view(Composer *c, UI *ui) {
    Id pop = comp_id(c, "complete"), ed = comp_id(c, "letter");
    char word[64] = "";
    Rect caret = {0};
    int wn = ui_has_focus(ui, ed) ? editor_word_before(c->ed, word, sizeof word, &caret) : 0;
    if (wn == 1 && word[0] == ':') wn = name_before(c->ed, word, sizeof word);
    Completing want = CMP_NONE;
    static int found[8];
    int n = 0;
    if (wn >= 3 && word[0] == ':') {
        if (word[wn - 1] == ':') { // ":tada:" says it all
            word[wn - 1] = 0;
            int e = emoji_exact(word + 1);
            word[wn - 1] = ':';
            if (e >= 0) {
                char s[64];
                emoji_with_tone(emoji_at(e), emoji_tone(), s);
                replace_word(c, word, s, NULL);
                emoji_used(e);
                wn = 0;
            }
        } else if (((word[1] | 32) >= 'a' && (word[1] | 32) <= 'z') || ((u8)word[1] >= 0xE0 && wn >= 1 + 2 * 3)) { // two letters, also Georgian ones
            n = emoji_search(word + 1, found, 6);
            if (n) want = CMP_EMOJI;
        }
    } else if (wn >= 1 && word[0] == ';') {
        for (int i = 0; i < template_count() && n < 6; i++) {
            const Template *t = template_at(i);
            const char *key = t->shortcut && *t->shortcut ? t->shortcut : t->name;
            if (*key == ';') key++;
            if (str_istarts(key, word + 1) || (wn > 2 && t->name && str_ifind(t->name, word + 1))) found[n++] = i;
        }
        if (n) want = CMP_SNIPPET;
    }
    if (want && c->cmp_off[0] && str_starts(word, c->cmp_off)) want = CMP_NONE;
    else if (!want && !wn) c->cmp_off[0] = 0;
    if (!want) {
        if (c->completing) ui_popup_close(ui, pop);
        c->completing = CMP_NONE;
        return;
    }
    if (c->completing != want) {
        c->completing = want;
        c->cmp_row = 0;
        ui_popup_open(ui, pop, (Rect){MAX(caret.x - 12, c->body.x), caret.y, 4, caret.h});
    } else if (!ui_popup_is_open(ui, pop)) { complete_close(c, ui, word); return; } // clicked away
    if (ui_key(ui, KEY_DOWN, 0)) c->cmp_row++;
    if (ui_key(ui, KEY_UP, 0)) c->cmp_row--;
    c->cmp_row = (c->cmp_row + n) % n;
    int take = ui_key(ui, KEY_ENTER, 0) || ui_key(ui, KEY_TAB, 0) ? c->cmp_row : -1;

    const Theme *t = ui->t;
    float rh = want == CMP_EMOJI ? 34 : 12 + 2 * ui_line(ui, 18), lh = ui_line(ui, 18), w = want == CMP_EMOJI ? 260 : 340;
    Rect b;
    if (!ui_popup_begin(ui, pop, w, (float)n * rh + 12, &b)) { complete_close(c, ui, word); return; } // Esc
    else {
        for (int i = 0; i < n; i++) {
            Rect r = {b.x + 6, b.y + 6 + (float)i * rh, b.w - 12, rh};
            Id id = ui_id(ui, "complete-%d", i);
            Hit h = ui_hit(ui, id, r);
            if (h.clicked) take = i;
            if (i == c->cmp_row) dl_rect(ui->d, r, t->select, 6);
            else if (h.hover) dl_rect(ui->d, r, t->hover, 6);
            if (want == CMP_EMOJI) {
                const Emoji *e = emoji_at(found[i]);
                char s[64], name[256];
                int said_n;
                const char *said = emoji_name(found[i], &said_n);
                emoji_with_tone(e, emoji_tone(), s);
                TextStyle st = ui_type(ui, T_BODY);
                st.size = 20;
                dl_label(ui->d, st, (Rect){r.x + 8, r.y, 28, r.h}, -1, t->text, s, (int)strlen(s));
                snprintf(name, sizeof name, "%.*s", said_n, said);
                ui_text(ui, (Rect){r.x + 44, r.y, r.w - 52, r.h}, T_BODY, t->text, -1, name);
                ui_access(ui, id, r, "option", name, NULL);
            } else {
                const Template *tp = template_at(found[i]);
                char line[120];
                template_line(tp, line, sizeof line);
                ui_text(ui, (Rect){r.x + 10, r.y + 6, r.w - 100, lh}, T_BODY_MED, t->text, -1, tp->name);
                ui_text(ui, (Rect){r.x + 10, r.y + 6 + lh, r.w - 20, lh}, T_SMALL, t->text2, -1, line);
                if (tp->shortcut && *tp->shortcut)
                    ui_textf(ui, (Rect){r.x + r.w - 90, r.y + 6, 80, lh}, T_SMALL, t->text2, 1, "%s%s", *tp->shortcut == ';' ? "" : ";", tp->shortcut);
                ui_access(ui, id, r, "option", tp->name, line);
            }
        }
        ui_popup_end(ui);
    }
    if (take >= 0) {
        if (want == CMP_EMOJI) {
            char s[64];
            emoji_with_tone(emoji_at(found[take]), emoji_tone(), s);
            emoji_used(found[take]);
            replace_word(c, word, s, NULL);
        } else use_template(c, template_at(found[take]), word);
        ui_popup_close(ui, pop);
        ui_focus(ui, ed);
    }
}

// ── The list of templates ───────────────────────────────────────
typedef struct { char *name, *subject, *key; } NewTemplate;
static void template_new(Buf *html, bool whole, void *user) {
    NewTemplate *is = user;
    if (whole) template_save(0, is->name, is->subject, html->p ? html->p : "", is->key);
    if (app.ui && !app.locked) ui_toast(app.ui, whole ? tr("Saved the template") : tr("The template was not saved: a picture in the letter could not be loaded. Try it again later."), NULL, NULL, NULL);
    free(is->name), free(is->subject), free(is->key), free(is);
}
void templates_view(Composer *c, UI *ui) {
    Id pop = comp_id(c, "templates");
    if (!ui_popup_is_open(ui, pop)) return;
    const Theme *t = ui->t;
    int shown[64], n = 0;
    const char *find = c->tpl_search.p ? c->tpl_search.p : "";
    for (int i = 0; i < template_count() && n < COUNT(shown); i++)
        if (!*find || str_ifind(template_at(i)->name, find)) shown[n++] = i;
    bool any = template_count() > 0;
    float lh = ui_line(ui, 18), rh = 16 + 2 * lh, list_h = n ? MIN((float)n * rh, 260) : 24 + 2 * ui_line(ui, 20);
    Rect b;
    if (!ui_popup_begin(ui, pop, 340, (any ? 52 : 12) + list_h + 57, &b)) return;
    cut_top(&b, 12);
    bool esc = false;
    if (any) {
        Rect f = cut_top(&b, 40);
        esc |= ui_field(ui, comp_id(c, "tpl-search"), (Rect){f.x + 12, f.y, f.w - 24, 32}, &c->tpl_search, (FieldOpt){.placeholder = tr("Search templates"), .icon = IC_SEARCH}) & FIELD_ESC;
    }
    Rect foot = cut_bottom(&b, 52);
    if (!n) {
        ui_text(ui, (Rect){b.x + 16, b.y + 10, b.w - 32, ui_line(ui, 20)}, T_BODY, t->text, -1, any ? tr("No template by that name") : tr("No templates yet"));
        ui_text(ui, (Rect){b.x + 16, b.y + 11 + ui_line(ui, 20), b.w - 32, ui_line(ui, 20)}, T_SMALL, t->text2, -1, tr("Write a letter once, keep it, and use it again."));
    } else {
        Scroll sc = ui_scroll_begin(ui, comp_id(c, "tpl-list"), (Rect){b.x, b.y, b.w, list_h}, (float)n * rh);
        for (int i = 0; i < n; i++) {
            const Template *tp = template_at(shown[i]);
            Rect r = {b.x + 6, b.y - *sc.offset + (float)i * rh, b.w - 12, rh};
            Id id = ui_id(ui, "tpl-%d", tp->id);
            Hit h = ui_hit(ui, id, r);
            if (h.hover || ui_focus_visible(ui, id)) dl_rect(ui->d, r, t->hover, 6);
            char line[120];
            template_line(tp, line, sizeof line);
            ui_text(ui, (Rect){r.x + 10, r.y + 8, r.w - 100, lh}, T_BODY_MED, t->text, -1, tp->name);
            ui_text(ui, (Rect){r.x + 10, r.y + 8 + lh, r.w - 20, lh}, T_SMALL, t->text2, -1, line);
            if (tp->shortcut && *tp->shortcut)
                ui_textf(ui, (Rect){r.x + r.w - 90, r.y + 8, 80, lh}, T_SMALL, t->text2, 1, "%s%s", *tp->shortcut == ';' ? "" : ";", tp->shortcut);
            ui_access(ui, id, r, "button", tp->name, line);
            if (h.clicked) {
                use_template(c, tp, NULL);
                ui_popup_close(ui, pop);
                c->focus_next = 3;
            }
        }
        ui_scroll_end(ui, &sc);
    }
    dl_rect(ui->d, (Rect){foot.x, foot.y, foot.w, 1}, t->line, 0);
    Rect row = {foot.x + 10, foot.y + 10, foot.w - 20, 32};
    if (c->tpl_naming) {
        Rect ok = cut_right(&row, ui_button_width(ui, IC_NONE, tr("Save"), 0));
        row.w -= 8;
        int f = ui_field(ui, comp_id(c, "tpl-name"), row, &c->tpl_name, (FieldOpt){.placeholder = tr("Name of the template")});
        if (f & FIELD_ESC) ui_capture_escape(ui), c->tpl_naming = false, ui_focus(ui, comp_id(c, any ? "tpl-search" : "tpl-new")); // one step back
        if ((ui_button(ui, comp_id(c, "tpl-save"), ok, IC_NONE, tr("Save"), c->tpl_name.n ? 0 : BTN_DISABLED) || (f & FIELD_ENTER)) && c->tpl_name.n) {
            Buf h = {0}, key = {0};
            buf_str(&h, "");
            if (c->d.plain) { Buf x = {0}; editor_text(c->ed, &x); lines_to_html(x.p ? x.p : "", &h); buf_free(&x); }
            else body_html(c, &h);
            buf_str(&key, "");
            for (const char *p = c->tpl_name.p, *end = p + c->tpl_name.n; p < end;) { // "Thank you" → ";thankyou"
                u32 cp = utf8_next(&p, end);
                if (cp_is_word(cp)) buf_utf8(&key, cp_lower(cp));
            }
            NewTemplate *is = xcalloc(1, sizeof *is);
            *is = (NewTemplate){xstrdup(c->tpl_name.p), xstrdup(c->subject.p ? c->subject.p : ""), key.p};
            files_into(c, &h, template_new, is);
            buf_free(&c->tpl_name);
            c->tpl_naming = false;
        }
    } else {
        int flags = BTN_QUIET | BTN_LEFT_ALIGN | (editor_empty(c->ed) ? BTN_DISABLED : 0);
        if (ui_button(ui, comp_id(c, "tpl-new"), (Rect){row.x, row.y, MIN(ui_button_width(ui, IC_PLUS, tr("Save this letter as a template"), flags), row.w - 88), 32}, IC_PLUS, tr("Save this letter as a template"), flags)) {
            c->tpl_naming = true;
            buf_free(&c->tpl_name);
            buf_str(&c->tpl_name, c->subject.p ? c->subject.p : "");
            ui_focus(ui, comp_id(c, "tpl-name"));
        }
        if (any && ui_button(ui, comp_id(c, "tpl-edit"), (Rect){row.x + row.w - 80, row.y, 80, 32}, IC_NONE, tr("Edit"), BTN_QUIET)) {
            ui_popup_close(ui, pop);
            settings_open(PAGE_TEMPLATES);
            if (app.ui) ui_repaint(app.ui);
        }
    }
    ui_popup_end(ui);
    if (esc) ui_popup_close(ui, pop);
}

// ── Spelling ────────────────────────────────────────────────────
static void spell_done(void *user) {
    (void)user;
    spell_ready = true;
    for (int i = 0; i < app.composers.n; i++) spell_apply(app.composers.v[i]), compose_redraw(app.composers.v[i]);
}
static void *spell_thread(void *langs) {
    if (spell_load(langs)) loop_post(spell_done, NULL); // without a dictionary nothing is called wrong
    free(langs);
    return NULL;
}
void spell_start(void) {
    static bool started;
    if (started || !cfg.spell) return;
    started = true;
    pthread_t t;
    char *langs = xstrdup(cfg.spell_langs);
    if (pthread_create(&t, NULL, spell_thread, langs) == 0) pthread_detach(t);
    else free(langs);
}
// The word the cursor is in; its offsets in the text
static bool word_at_cursor(Editor *e, char *out, int max, int *from, int *to) {
    Buf b = {0};
    buf_str(&b, "");
    editor_text(e, &b);
    int s, z, n = (int)b.n;
    editor_selection(e, &s, &z);
    s = CLAMP(s, 0, n);
    int a = s, k = s;
    while (a > 0) {
        int p = utf8_prev(b.p, a);
        const char *q = b.p + p;
        u32 cp = utf8_next(&q, b.p + n);
        if (!cp_is_word(cp) && cp != '\'' && cp != 0x2019) break;
        a = p;
    }
    while (k < n) {
        const char *q = b.p + k;
        u32 cp = utf8_next(&q, b.p + n);
        if (!cp_is_word(cp) && cp != '\'' && cp != 0x2019) break;
        k = (int)(q - b.p);
    }
    bool ok = k > a && k - a < max && (z == s || (s == a && z == k));
    if (ok) snprintf(out, (size_t)max, "%.*s", k - a, b.p + a), *from = a, *to = k;
    buf_free(&b);
    return ok;
}
enum { SP_FIRST = 1, SP_LEARN = 20, SP_CUT, SP_COPY, SP_PASTE, SP_ALL };
void spell_menu(Composer *c, UI *ui, Editor *e, Id id, Rect r) {
    Id menu = ui_id(ui, "letter-menu-%llu", (unsigned long long)id);
    static char sug[5][64];
    static int n_sug, from, to;
    if (ui_hit(ui, id, r).right_clicked) {
        n_sug = 0;
        c->spell_word[0] = 0;
        char w[64];
        if (cfg.spell && spell_ready && word_at_cursor(e, w, sizeof w, &from, &to) && !word_ok(w, (int)strlen(w), NULL)) {
            snprintf(c->spell_word, sizeof c->spell_word, "%s", w);
            n_sug = spell_suggest(w, (int)strlen(w), sug, COUNT(sug));
        }
        ui_menu_open(ui, menu, ui->mx, ui->my);
    }
    if (!ui_menu_is_open(ui, menu)) return;
    MenuItem m[32];
    int n = 0;
    for (int i = 0; i < n_sug; i++) m[n++] = (MenuItem){.label = sug[i], .id = SP_FIRST + i};
    if (c->spell_word[0]) {
        if (!n_sug) m[n++] = (MenuItem){.label = tr("No suggestions"), .id = 99, .disabled = true};
        m[n++] = (MenuItem){.label = arena_printf(&ui->frame, tr("Add “%s” to the dictionary"), c->spell_word), .icon = IC_PLUS, .id = SP_LEARN};
        m[n++] = (MenuItem){0};
    }
    int a, b;
    editor_selection(e, &a, &b);
    m[n++] = (MenuItem){.label = tr("Cut"), .icon = IC_CUT, .shortcut = "ctrl+x", .id = SP_CUT, .disabled = a == b};
    m[n++] = (MenuItem){.label = tr("Copy"), .icon = IC_COPY, .shortcut = "ctrl+c", .id = SP_COPY, .disabled = a == b};
    m[n++] = (MenuItem){.label = tr("Paste"), .icon = IC_PASTE, .shortcut = "ctrl+v", .id = SP_PASTE};
    m[n++] = (MenuItem){0};
    m[n++] = (MenuItem){.label = tr("Select all"), .shortcut = "ctrl+a", .id = SP_ALL};
    MenuItem extra[12];
    int more = editor_table_menu(e, extra, COUNT(extra));
    if (more) m[n++] = (MenuItem){0};
    for (int i = 0; i < more; i++) m[n++] = extra[i];
    int got = ui_menu(ui, menu, m, n, false);
    if (!got) return;
    ui_focus(ui, id);
    if (editor_menu_run(ui, e, got)) { compose_touch(c); return; }
    if (got >= SP_FIRST && got < SP_FIRST + n_sug) {
        editor_select(e, from, to);
        editor_replace_selection(e, sug[got - SP_FIRST]);
        compose_touch(c);
    } else if (got == SP_LEARN) {
        spell_learn(c->spell_word);
        editor_set_spell(e, word_ok, NULL);
    } else { // what the keys do
        int key = got == SP_CUT ? 'x' : got == SP_COPY ? 'c' : got == SP_PASTE ? 'v' : 'a';
        ui_event(ui, &(Event){.type = EV_KEY, .key = key, .mods = MOD_CTRL, .down = true});
        ui_repaint(ui);
    }
}
