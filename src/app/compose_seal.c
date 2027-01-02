// Signed and encrypted letters: put together here as one finished message. While
// a letter is to be encrypted, neither its drafts nor its files go to the server.
#include "app/compose.h"
#include "app/reader_look.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include "pim/pgp_mail.h"
#include "pim/pim.h"
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

static void forget(Buf *b) {
    if (b->p) wipe(b->p, b->cap ? b->cap : b->n);
    buf_free(b);
}
// OpenPGP when it can do what is asked, else S/MIME
static CryptKind kind_for(const Draft *d, const char *me, const char *const *to) {
    KeyInfo k;
    char missing[256];
    bool pgp = (!d->sign || (pgp_find(me, &k) && k.secret)) && (!d->encrypt || pgp_crypt_ready(CRYPT_PGP, to, missing));
    return pgp ? CRYPT_PGP : CRYPT_SMIME;
}
typedef struct {
    int num;
    CryptKind kind;
    bool sign, encrypt, ok;
    Buf open, out, pass;
    char *from, **to, **bcc, **asked, error[768]; // asked: what the person has said yes to, smime_accept
} Job;
static void names_free(char **v) { for (int i = 0; v[i]; i++) free(v[i]); free(v); }
static void job_free(Job *j) {
    forget(&j->open), forget(&j->pass);
    buf_free(&j->out);
    names_free(j->to), names_free(j->bcc), names_free(j->asked);
    free(j->from), free(j);
}
static void sealed(void *user) {
    Job *j = user;
    Composer *c = compose_by_num(j->num);
    if (c && c->sealing) {
        c->sealing = false;
        if (j->ok && !c->seal_pass.n) c->seal_pass = j->pass, j->pass = (Buf){.secret = true}; // until it has gone: it may have to be sealed once more
        if (j->ok && send_anew(c)) {} // this one is of what it was before
        else if (j->ok) {
            free(c->d.sealed);
            c->d.sealed = j->out.p;
            j->out = (Buf){0};
            seal_done(c);
        } else if (certs_left(c) || (smime_in_doubt(j->error) && !c->cert_again)) c->cert_again = true, send_looks(c); // something was found out meanwhile: it was not encrypted, and now it is asked
        else {
            snprintf(c->seal_error, sizeof c->seal_error, "%s", j->error);
            send_stays(c, true);
            c->seal_ask = c->seal_new = true;
            compose_speaks(c);
        }
        compose_redraw(c);
    }
    job_free(j);
}
static void *seal_thread(void *user) { // a passphrase is slow to try, on purpose
    Job *j = user;
    smime_accept(j->asked);
    j->ok = pgp_crypt_letters(j->kind, j->open.p, j->open.n, j->from, (const char *const *)j->to, (const char *const *)j->bcc, j->sign, j->encrypt, j->pass.n ? j->pass.p : NULL, &j->out, j->error);
    smime_accept(NULL);
    loop_post(sealed, j);
    return NULL;
}
enum { IN_TO = 1, IN_CC = 2, IN_BCC = 4 };
static char **people_in(const Draft *d, int lines) { // copies, ending with NULL
    const Addrs *all[] = {&d->to, &d->cc, &d->bcc};
    Vec(char *) to = {0};
    for (int f = 0; f < 3; f++) if (lines >> f & 1) for (int i = 0; i < all[f]->n; i++) vec_push(&to, xstrdup(all[f]->v[i].email));
    vec_push(&to, NULL);
    return to.v;
}
static char **everybody(const Draft *d) { return people_in(d, IN_TO | IN_CC | IN_BCC); }
// The quotation is packed, because the box hung when it was taken over (400). A finished message is not opened again before it goes, so it is
// cleaned here. By a thread, for it may take seconds; then everything from the beginning. The same for the letter of a draft and its signature,
// also when nothing is sealed: only a quotation is cleaned by whoever sends it (857)
enum { OF_QUOTE, OF_LETTER, OF_SIGN, PIECES };
typedef struct { int num; char *was[PIECES], *html[PIECES]; bool ok[PIECES]; } Cleaning; // was: as it was given; html: what became of it
static void cleaning_free(Cleaning *j) {
    for (int i = 0; i < PIECES; i++) for (int k = 0; k < 2; k++) {
        char *s = k ? j->was[i] : j->html[i];
        if (s) explicit_bzero(s, strlen(s)), free(s); // it may be to be encrypted
    }
    free(j);
}
static bool quote_packed(const Draft *d) { return (d->sign || d->encrypt) && !d->plain && !d->redirect && raw_packed(d->html); }
static void cleaned(void *user) {
    Cleaning *j = user;
    Composer *c = compose_by_num(j->num);
    if (c && c->sealing) {
        c->sealing = false;
        if (j->html[OF_QUOTE] && j->ok[OF_QUOTE]) free(c->quote_raw), c->quote_raw = j->html[OF_QUOTE], j->html[OF_QUOTE] = NULL;
        for (int i = OF_LETTER; i <= OF_SIGN; i++) if (j->html[i] && j->ok[i]) letter_cleaned(c, i == OF_SIGN, j->was[i], j->html[i]), j->html[i] = NULL;
        const bool good = j->ok[OF_QUOTE] && j->ok[OF_LETTER] && j->ok[OF_SIGN];
        if (!good || !send_anew(c)) {
            if (good) letter_collect(c);
            if (good && !quote_packed(&c->d) && !letter_unread(c)) send_goes_on(c);
            else {
                snprintf(c->seal_error, sizeof c->seal_error, "%s", j->ok[OF_QUOTE] && !quote_packed(&c->d) ? tr("The formatting and the pictures of this letter could not be checked just now, so nothing was sent. Send it again in a moment, or remove them.")
                                                                         : tr("The letter you quote could not be read just now, so nothing was sent. Send it again in a moment, or take the quotation out."));
                send_stays(c, true);
                c->seal_ask = c->seal_new = true;
                compose_speaks(c);
            }
        }
        compose_redraw(c);
    }
    cleaning_free(j);
}
static void *clean_thread(void *user) {
    Cleaning *j = user;
    bool here = true; // each may take seconds: when the box hangs for one, the others are not tried as well
    for (int i = 0; i < PIECES; i++) j->ok[i] = !j->html[i] || (here = here && raw_clean(&j->html[i]));
    loop_post(cleaned, j);
    return NULL;
}
void pass_forget(Composer *c) { forget(&c->seal_pass); }
static bool no_thread(Composer *c) { // false, for seal_letter
    snprintf(c->seal_error, sizeof c->seal_error, "%s", tr("The computer is short of memory. Close some programs and try again."));
    c->seal_ask = c->seal_new = true;
    return false;
}
const char *not_yet_words(const Composer *c) { // it is not sent, and nothing is wrong with it
    const Account *a = account_get(c->d.account);
    bool trouble = a && a->state == ACC_ERROR;
    for (int i = 0; !a && i < account_count(); i++) trouble |= account_at(i)->state == ACC_ERROR;
    return trouble ? tr("The mail server has a problem just now, so the letter was not sent. Try again in a moment.") : tr("Fosta is still connecting, so the letter was not sent. Try again in a moment.");
}
bool seal_letter(Composer *c) {
    Draft *d = &c->d;
    goes_note(c);
    free(d->sealed);
    d->sealed = NULL;
    const bool seals = d->sign || d->encrypt;
    if (!seals && !letter_unread(c)) return true;
    const Identity *me = letter_identity(c);
    c->seal_error[0] = 0;
    if (seals && !me) { // who writes stands inside of the finished letter, and is not known before the account has been connected once (562)
        snprintf(c->seal_error, sizeof c->seal_error, "%s", account_count() ? not_yet_words(c)
                                                                           : tr("There is no account to send it with. Add one, then send the letter."));
        c->seal_ask = c->seal_new = true;
        return false;
    }
    if (seals && letter_nobody(c)) { // he has gone since Send, and the first one only stands in for looks: the finished letter would bear a name that nobody has chosen (794)
        char gone[300];
        if (d->from) snprintf(gone, sizeof gone, tr("You can no longer send as %.200s"), d->from); else snprintf(gone, sizeof gone, "%s", tr("The sender you chose is no longer there"));
        snprintf(c->seal_error, sizeof c->seal_error, "%s. %s", gone, tr("Choose another one in the line From."));
        c->show_from = true;
        c->seal_ask = c->seal_new = true;
        return false;
    }
    const bool quote = quote_packed(d) && c->quote_raw;
    if (quote || letter_unread(c)) {
        Cleaning *j = xcalloc(1, sizeof *j);
        j->num = c->num;
        if (quote) j->html[OF_QUOTE] = xstrdup(c->quote_raw);
        for (int i = OF_LETTER; i <= OF_SIGN; i++) if ((j->was[i] = letter_unread_part(c, i == OF_SIGN))) {
            Buf b = {0};
            raw_pack(j->was[i], &b);
            j->html[i] = b.p;
        }
        pthread_t t;
        if (pthread_create(&t, NULL, clean_thread, j)) { cleaning_free(j); return no_thread(c); }
        pthread_detach(t);
        c->sealing = true;
        return false;
    }
    // The message is built on this machine: every file has to be here
    for (int i = 0; i < d->files.n && !c->seal_error[0]; i++) {
        const OutFile *f = &d->files.v[i];
        if (f->data.n || !f->size || (f->path && access(f->path, R_OK) == 0)) continue;
        snprintf(c->seal_error, sizeof c->seal_error, d->encrypt ? tr("“%.120s” is not on this computer. Attach it once more, then the letter can be encrypted.")
                                                                   : tr("“%.120s” is not on this computer. Attach it once more, then the letter can be signed."), f->name);
    }
    if (d->as_attachment) snprintf(c->seal_error, sizeof c->seal_error, "%s", d->encrypt ? tr("A letter that is attached whole cannot be encrypted. Save it as a file and attach that.")
                                                                                    : tr("A letter that is attached whole cannot be signed. Save it as a file and attach that."));
    if (c->seal_error[0]) { c->seal_ask = c->seal_new = true; return false; }
    Job *j = xcalloc(1, sizeof *j);
    j->num = c->num;
    j->from = xstrdup(me->email);
    j->to = people_in(d, IN_TO | IN_CC), j->bcc = people_in(d, IN_BCC), j->asked = send_approved(c);
    char **all = everybody(d);
    j->kind = kind_for(d, j->from, (const char *const *)all);
    names_free(all);
    j->sign = d->sign, j->encrypt = d->encrypt;
    j->pass = c->seal_pass;
    c->seal_pass = (Buf){.secret = true};
    const int bad = mime_build(d, me, &j->open);
    if (bad >= 0) { // it would go along empty, or as something else than what was attached, and nobody would hear of it (705)
        if (file_as_it_was(c, bad)) { c->seal_pass = j->pass, j->pass = (Buf){.secret = true}; job_free(j); return false; } // and then on (go)
        const OutFile *f = &d->files.v[bad];
        struct stat st;
        char why[256];
        file_unread(f->path, why);
        if (!stat(f->path, &st) && S_ISREG(st.st_mode) && !access(f->path, R_OK)) snprintf(c->seal_error, sizeof c->seal_error, tr("“%.120s” has changed since it was attached. Attach it once more."), f->name);
        else snprintf(c->seal_error, sizeof c->seal_error, "%.120s: %s", f->name, why);
        c->seal_ask = c->seal_new = true;
        job_free(j);
        return false;
    }
    pthread_t t;
    if (pthread_create(&t, NULL, seal_thread, j)) {
        job_free(j);
        return no_thread(c);
    }
    pthread_detach(t);
    c->sealing = true;
    return false;
}

// ── Keys that came with their letters (Autocrypt) ───────────────
typedef struct { int num; u64 what; bool answers; char *from, **to; AutocryptAdvice got; } Question;
static void advised(void *user) {
    Question *q = user;
    Composer *c = compose_by_num(q->num);
    if (c && c->advice_for == q->what && c->advice != q->got) { c->advice = q->got; compose_redraw(c); }
    for (int i = 0; q->to[i]; i++) free(q->to[i]);
    free(q->to), free(q->from), free(q);
}
static void *advice_thread(void *user) {
    Question *q = user;
    q->got = pgp_autocrypt_advice(q->from, (const char *const *)q->to, q->answers);
    loop_post(advised, q);
    return NULL;
}
void advice_ask(Composer *c) {
    const Identity *me = letter_identity(c);
    const Addrs *all[] = {&c->d.to, &c->d.cc, &c->d.bcc};
    u64 h = 1;
    for (int f = 0; f < 3; f++) for (int i = 0; i < all[f]->n; i++) h = h * 31 + hash_str(all[f]->v[i].email);
    if (me) h = h * 31 + hash_str(me->email);
    h = h * 31 + c->about;
    if (h == c->advice_for) return;
    c->advice_for = h;
    c->advice = AC_NONE;
    if (!me || !recipients(c)) return;
    const Email *e = c->d.reply_to_email ? email_get(c->d.reply_to_email) : NULL;
    Question *q = xcalloc(1, sizeof *q);
    *q = (Question){.num = c->num, .what = h, .answers = about_secret(e) != ABOUT_NOTHING && about_secret(e) != ABOUT_MISSING, .from = xstrdup(me->email), .to = everybody(&c->d)};
    pthread_t t;
    if (pthread_create(&t, NULL, advice_thread, q)) c->advice_for = 0;
    else pthread_detach(t);
}
// ── Was a certificate withdrawn? ────────────────────────────────
void certs_unsure(Composer *c, CertsUnsure *out) {
    const Identity *me = letter_identity(c);
    if (!c->d.encrypt || !me || !recipients(c) || app.demo) return; // from the demo nothing goes anywhere, and nobody looks
    char **all = everybody(&c->d);
    const bool pgp = kind_for(&c->d, me->email, (const char *const *)all) == CRYPT_PGP;
    names_free(all);
    if (pgp) return;
    const Addrs *lists[] = {&c->d.to, &c->d.cc, &c->d.bcc};
    char **asked = send_approved(c);
    for (int f = 0; f < 4; f++) for (int i = 0; i < (f < 3 ? lists[f]->n : 1); i++) { // the last: it is encrypted for its writer as well, and whoever has stolen his key reads it too
        CertUnsure u = {.email = f < 3 ? lists[f]->v[i].email : me->email, .name = f < 3 ? lists[f]->v[i].name : NULL};
        u.mine = str_ieq(u.email, me->email);
        u.list = smime_list_of(u.email, u.id);
        const ListsMean m = lists_mean(&u.list);
        if (!*u.id || m == LISTS_CLEAR || m == LISTS_KNOWN) continue; // no certificate at all: said elsewhere
        smime_doubt(u.id, &u.list, u.doubt);
        bool known = false;
        for (int k = 0; asked[k] && !known; k++) known = str_eq(asked[k], u.doubt) && lists_mean(&u.list) != LISTS_GONE;
        for (int k = 0; k < out->n && !known; k++) known = str_eq(out->v[k].id, u.id); // he stands in two lines
        if (!known) vec_push(out, u);
    }
    names_free(asked);
}
bool certs_left(Composer *c) {
    CertsUnsure v = {0};
    certs_unsure(c, &v);
    const bool left = v.n;
    vec_free(&v);
    return left;
}
bool certs_wait(Composer *c) {
    enum { PATIENCE = 6 }; // seconds. It began when he was put into the line To, so mostly it is over by now
    CertsUnsure v = {0};
    bool comes = false;
    if (!c->cert_since) c->cert_since = now_s();
    const double waited = now_s() - c->cert_since;
    if (waited < PATIENCE) certs_unsure(c, &v);
    for (int i = 0; i < v.n; i++) comes |= lists_mean(&v.v[i].list) == LISTS_WAIT;
    vec_free(&v);
    if (c->cert_waits && !comes) log_msg("send: waited %.2f s for the lists of issuers", waited);
    return c->cert_waits = comes;
}
// ── What it answers ─────────────────────────────────────────────
static bool ends_with(const char *s, const char *end) { size_t n = strlen(s), k = strlen(end); return n > k && str_ieq(s + n - k, end); }
// plan.pdf.gpg, plan.pdf.asc, message.asc; but .asc is a signature or somebody's key as well
typedef enum { NAMED_OPEN, NAMED_SEALED, NAMED_ASC } Named; // the last: unless the file whose signature it would be lies beside it
static Named named(const char *name, const char *type) {
    if (str_ieq(type, "application/pgp-signature") || str_ieq(type, "application/pgp-keys")) return NAMED_OPEN;
    if (ends_with(name, ".gpg") || ends_with(name, ".pgp") || ends_with(name, ".p7m")) return NAMED_SEALED;
    if (!ends_with(name, ".asc")) return NAMED_OPEN;
    if (str_istarts(name, "message") || str_istarts(name, "encrypted")) return NAMED_SEALED;
    return memchr(name, '.', strlen(name) - 4) ? NAMED_ASC : NAMED_OPEN; // 0xABCD.asc, key.asc
}
static bool signs(const char *asc, const char *other) { const size_t n = strlen(asc) - 4; return other && strlen(other) == n && !strncasecmp(other, asc, n); }
static bool file_sealed(const Email *e, const Attachment *f) {
    const Named is = named(f->name ? f->name : "", f->type ? f->type : "");
    for (int i = 0; is == NAMED_ASC && i < e->files.n; i++) if (signs(f->name, e->files.v[i].name)) return false;
    return is != NAMED_OPEN;
}
// A letter that is attached whole says only inside whether it was encrypted. When this one is answered it is read, by a thread
typedef struct { u64 key; Sealed is; bool asked; } Within; // UNKNOWN and not asked: it could not be read
static Vec(Within) within;
static u64 within_key(int email, const Attachment *f) { return hash_str(f->blob ? f->blob : "") * 31 + (u64)email; }
static Within *within_of(u64 key) {
    for (int i = 0; i < within.n; i++) if (within.v[i].key == key) return &within.v[i];
    return NULL;
}
// Whether somebody has to look into it to know: a letter, one of Outlook's files, what is called encrypted, and what neither its kind nor its name tells. Until then it may be encrypted.
// Any other is what it says it is: it is not fetched for this, and an answer does not wait for it, unless what lies here of it already shows something else
static bool left_open(const Email *e, const Attachment *f) {
    const char *type = f->type ? f->type : "", *name = f->name ? f->name : "";
    if (f->cid && str_istarts(type, "image/")) return false; // it stands in the text
    if (mail_held(type, name, NULL, 0) != HOLDS_NO_MAIL) return true;
    const void *p;
    size_t n;
    if (f->blob && mail_blob_begin(e->id, f->blob, &p, &n) && outlook_begins(p, n)) return true;
    if (str_ieq(type, "application/pgp-signature") || str_ieq(type, "application/pgp-keys") || str_ifind(type, "pkcs7-signature")) return false;
    if (str_ifind(type, "pkcs7")) return !(e->flags & F_OPAQUE); // there it is the letter itself, which email_seal knows
    if (str_istarts(type, "application/pgp") || file_sealed(e, f)) return true;
    for (int i = 0; ends_with(name, ".asc") && i < e->files.n; i++) if (signs(name, e->files.v[i].name)) return false;
    return ends_with(name, ".asc");
}
static Sealed letter_within(const Email *e, const Attachment *f) {
    if (file_known_sealed(e->id, f)) return SEALED_YES;
    const Within *w = within_of(within_key(e->id, f));
    return w ? w->is : left_open(e, f) ? SEALED_UNKNOWN : SEALED_NO;
}
static Sealed parts_seal(const Mime *m);
static Sealed whole_seal(const Mime *m) { const Sealed is = parts_seal(m); return is == SEALED_NO && mime_cut(m) ? SEALED_UNKNOWN : is; }
static Sealed outlook_seal(const void *p, size_t n) { // of one of Outlook's files. A thread waits for it
    Buf plain = {0};
    const OutlookRead read = outlook_foreign(p, n, NULL, NULL, &plain);
    Mime *m = read != OUTLOOK_NOT ? mime_foreign(plain.p, plain.n, NULL) : NULL;
    Sealed is = m ? whole_seal(m) : SEALED_UNKNOWN;
    if (is == SEALED_NO && read == OUTLOOK_SOME) is = SEALED_UNKNOWN; // nobody has looked into the rest
    mime_free(m);
    forget(&plain);
    return is;
}
// The one rule for all mail that is attached, in whatever it came and however deep: YES: something in it is encrypted; UNKNOWN: something in it was not looked into
static Sealed parts_seal(const Mime *m) {
    Sealed all = SEALED_NO;
    for (const Mime *first = m; m; m = m->next) {
        const char *type = m->type ? m->type : "", *name = m->name ? m->name : "";
        Sealed is = SEALED_NO;
        Named says = named(name, type);
        for (const Mime *o = first; o && says == NAMED_ASC; o = o->next) if (signs(name, o->name)) says = NAMED_OPEN;
        if (says != NAMED_OPEN) return SEALED_YES;
        if (str_ifind(type, "pkcs7-mime")) { // or signed in one piece, which has to be opened to tell
            char *whole = mime_header(m->headers ? m->headers : "", "Content-Type", false);
            is = str_ifind(whole, "signed-data") ? SEALED_UNKNOWN : SEALED_YES;
            free(whole);
        } else if (str_ieq(type, "multipart/encrypted") || str_ieq(type, "application/pgp-encrypted")) is = SEALED_YES;
        else if (m->body.n && memmem(m->body.p, str_istarts(type, "text/") ? m->body.n : MIN(m->body.n, 4096), "-----BEGIN PGP MESSAGE-----", 27)) is = SEALED_YES;
        else if (outlook_begins(m->body.p, m->body.n)) is = outlook_seal(m->body.p, m->body.n); // each is smaller than what it lies in
        else if (!m->child && mail_held(m->type, m->name, m->body.p ? m->body.p : "", m->body.n) != HOLDS_NO_MAIL) is = SEALED_UNKNOWN; // too deep, or under another kind
        else if (m->boundary && !m->child) is = SEALED_UNKNOWN; // the same: it has parts, and they have not been taken apart
        if (is != SEALED_YES && m->child) { Sealed in = parts_seal(m->child); if (in != SEALED_NO) is = in; }
        if (is == SEALED_YES) return is;
        if (is == SEALED_UNKNOWN) all = is;
    }
    return all;
}
typedef struct { u64 key; int email; Buf raw; Sealed is; char *type, *name; } Within_;
static void within_told(void *user) {
    Within_ *j = user;
    Within *w = within_of(j->key);
    if (w) w->is = j->is, w->asked = false;
    for (int i = 0; i < app.composers.n; i++) {
        const Draft *d = &app.composers.v[i]->d;
        if (d->reply_to_email == j->email || d->forward_email == j->email) compose_redraw(app.composers.v[i]);
    }
    forget(&j->raw);
    free(j->type), free(j->name);
    free(j);
}
static bool head_line(const char *p, size_t n) { // "From: ...": a letter, whatever the file is called
    size_t k = 0;
    while (k < n && k < 60 && (((p[k] | 32) >= 'a' && (p[k] | 32) <= 'z') || p[k] == '-')) k++;
    return k > 1 && k < n && p[k] == ':';
}
static void *within_thread(void *user) {
    Within_ *j = user;
    const MailHeld holds = mail_held(j->type, j->name, j->raw.p, j->raw.n);
    const bool outlook = outlook_begins(j->raw.p, j->raw.n), letter = holds == HOLDS_LETTER || head_line(j->raw.p, j->raw.n);
    Mime *m = !outlook && letter ? mime_foreign(j->raw.p, j->raw.n, NULL) : NULL;
    if (outlook) j->is = outlook_seal(j->raw.p, j->raw.n);
    else if (holds == HOLDS_TNEF || holds == HOLDS_MSG) {} // it is called so, and is none: nobody knows
    else if (!letter) j->is = memmem(j->raw.p, MIN(j->raw.n, 4096), "-----BEGIN PGP MESSAGE-----", 27) ? SEALED_YES : SEALED_NO; // a picture, a table: no mail is in it
    if (m) j->is = whole_seal(m);
    if (m) mime_free(m);
    loop_post(within_told, j);
    return NULL;
}
static void within_here(const void *p, size_t n, const char *err, void *user) {
    Within_ *j = user;
    if (!err && !n) j->is = SEALED_NO; // it is empty
    if (err || !p || !n) { loop_post(within_told, j); return; }
    buf_add(&j->raw, p, n);
    pthread_t t;
    if (pthread_create(&t, NULL, within_thread, j)) loop_post(within_told, j);
    else pthread_detach(t);
}
// The earlier letters that this one answers: what it quotes may be out of there. By their names, in all mailboxes: one that was encrypted often has another
// subject outside, and then the server puts it into another conversation; and it may lie in another account
typedef struct { u64 of; int last, n, *v; bool missing; } Before;
static const Before *before(const Email *e) { // asked in every frame, for each letter that lies open
    static Before all[8];
    static int next;
    const u64 of = hash_str(e->references ? e->references : "") * 31 + hash_str(e->in_reply_to ? e->in_reply_to : "") * 7 + (u64)e->id;
    for (int i = 0; i < COUNT(all); i++) if (all[i].of == of && all[i].last == email_last()) return &all[i];
    Before *b = &all[next++ % COUNT(all)];
    free(b->v);
    *b = (Before){.of = of, .last = email_last()};
    const int found = emails_named(e->account, e->references, e->in_reply_to, &b->v, &b->missing);
    for (int i = 0; i < found; i++) if (b->v[i] != e->id) b->v[b->n++] = b->v[i];
    return b;
}
void about_learn(const Email *e) {
    enum { MOST = 40 << 20 };
    if (!e || email_seal(e) == SEALED_YES) return;
    const Before *b = before(e);
    Vec(int) all = {0};
    for (int i = 0; i < b->n; i++) vec_push(&all, b->v[i]); // of our own: letters may come meanwhile
    for (int i = 0; i < all.n; i++) { // PGP that stands in the text itself may begin after the few words that are known of each letter
        const Email *o = email_get(all.v[i]);
        if (o && o->body != BODY_READY && email_seal(o) != SEALED_YES) mail_want_body(o->id);
    }
    vec_free(&all);
    if (e->body != BODY_READY) { mail_want_body(e->id); if (e->body != BODY_READY) return; } // the files are known with the words
    const int id = e->id;
    for (int i = 0; (e = email_get(id)) && i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        if (!f->blob || f->size > MOST || letter_within(e, f) != SEALED_UNKNOWN) continue;
        const u64 key = within_key(id, f);
        Within *w = within_of(key);
        if (w && w->asked) continue;
        if (w) w->asked = true; else vec_push(&within, ((Within){key, SEALED_UNKNOWN, true}));
        Within_ *j = xcalloc(1, sizeof *j);
        *j = (Within_){.key = key, .email = id, .is = SEALED_UNKNOWN, .type = xstrdup(f->type ? f->type : ""), .name = xstrdup(f->name ? f->name : "")};
        mail_blob(id, f->blob, within_here, j);
    }
}
bool about_looking(const Email *e) {
    if (e->body == BODY_LOADING) return true;
    const Before *b = before(e);
    for (int i = 0; i < b->n; i++) { const Email *o = email_get(b->v[i]); if (o && o->body == BODY_LOADING) return true; }
    for (int i = 0; i < e->files.n; i++) {
        const Within *w = within_of(within_key(e->id, &e->files.v[i]));
        if (w && w->asked) return true;
    }
    return false;
}
static bool only_said(About a) { return a == ABOUT_MISSING; } // nothing goes on for it
// Has anybody here a key? To whom encrypted letters are nothing it is no news that an earlier one is not here, as so often; and on a list there are none. While the first mail is
// still coming it is said as well, and goes when that letter is here: until then nobody can tell, and nothing may go out as if it were known
static bool holds_key(int account) {
    const Account *a = account_get(account);
    KeyInfo k;
    for (int i = 0; a && i < a->identities.n; i++) if (smime_has(a->identities.v[i].email, true) || (pgp_find(a->identities.v[i].email, &k) && k.secret)) return true;
    return false;
}
// own: it is this letter itself that is not known, not an earlier one
static About about_find(const Email *e, bool *own) {
    *own = false;
    if (!e) return ABOUT_NOTHING;
    const Sealed is = email_seal(e);
    if (is == SEALED_YES) return ABOUT_SEALED;
    bool within_ = false, file = false, reply = false, sure = is == SEALED_NO && e->body == BODY_READY; // its files are known only with its words, and so is what stands further down in them
    for (int i = 0; i < e->files.n; i++) {
        const Attachment *f = &e->files.v[i];
        const Sealed in = letter_within(e, f);
        within_ |= in == SEALED_YES;
        file |= file_sealed(e, f);
        sure &= in == SEALED_NO; // one that is too large, or cannot be fetched or read to its end, may be encrypted
    }
    *own = !sure;
    const Before *b = before(e);
    bool missing = b->missing;
    for (int i = 0; i < b->n; i++) {
        const Email *o = email_get(b->v[i]);
        const Sealed was = o ? email_seal(o) : SEALED_NO;
        missing |= !o; // deleted since
        if (!o || (was == SEALED_NO && o->body == BODY_READY)) continue;
        if (was == SEALED_YES) reply = true; else sure = false;
    }
    missing = missing && !e->list_id && holds_key(e->account);
    return within_ ? ABOUT_WITHIN : !sure ? ABOUT_UNKNOWN : file ? ABOUT_FILE : reply ? ABOUT_REPLY : missing ? ABOUT_MISSING : ABOUT_NOTHING; // of all of them the one that asks for most care: for the first two Encrypt is on whoever has a key
}
About about_secret(const Email *e) { return about_find(e, &(bool){0}); }
bool about_sealed_near(const Email *e) {
    for (int i = 0; i < e->files.n; i++) if (file_sealed(e, &e->files.v[i])) return true;
    const Before *b = before(e);
    for (int i = 0; i < b->n; i++) { const Email *o = email_get(b->v[i]); if (o && email_seal(o) == SEALED_YES) return true; }
    return false;
}
bool about_open_so_far(const Email *e) {
    bool own;
    const About a = about_find(e, &own);
    return a == ABOUT_NOTHING || a == ABOUT_MISSING || (a == ABOUT_UNKNOWN && !about_sealed_near(e) && (!own || (e->body != BODY_READY && email_seal(e) == SEALED_NO && !(e->flags & F_ATTACH))));
}
static const Email *original(const Composer *c) {
    const Draft *d = &c->d;
    int id = d->reply_to_email > 0 ? d->reply_to_email : d->forward_email > 0 ? d->forward_email : 0;
    return id && !c->redirect ? email_get(id) : NULL; // redirected it goes on as it came
}
// Every letter is encrypted for its writer as well, or it could not be read again
static bool all_have_keys(const Composer *c, const Addr **missing, bool *me_not) {
    const Identity *me = letter_identity((Composer *)c);
    KeyInfo k;
    bool pgp = me && pgp_find(me->email, &k) && k.encrypts && !k.expired, smime = me && smime_has(me->email, false);
    *missing = NULL;
    *me_not = !pgp && !smime;
    if (!can_encrypt(c, missing)) return false;
    const Addrs *all[] = {&c->d.to, &c->d.cc, &c->d.bcc}; // of the same kind as theirs
    for (int f = 0; f < 3; f++) for (int i = 0; i < all[f]->n; i++) {
        pgp &= pgp_find(all[f]->v[i].email, &k) && k.encrypts && !k.expired;
        smime &= smime_has(all[f]->v[i].email, false);
    }
    return pgp || smime;
}
static u64 about_state(const Composer *c, const Email *e) {
    const Identity *me = letter_identity((Composer *)c);
    const Addrs *all[] = {&c->d.to, &c->d.cc, &c->d.bcc};
    const Before *b = before(e);
    u64 here = b->missing && !e->list_id && holds_key(e->account); // the first mail may still be coming, or a key be made
    for (int i = 0; i < b->n; i++) { const Email *o = email_get(b->v[i]); here = here * 31 + !o + 2 * (o && o->body == BODY_READY); }
    u64 h = hash_bytes(&(i64[]){e->id, e->flags, e->files.n, e->body == BODY_READY, b->n, recipients(c), mail_online(), (i64)here}, 8 * sizeof(i64), 7);
    for (int f = 0; f < 3; f++) for (int i = 0; i < all[f]->n; i++) h = h * 31 + hash_str(all[f]->v[i].email);
    for (int i = 0; i < e->files.n; i++) h = h * 31 + (u64)letter_within(e, &e->files.v[i]);
    return (h * 31 + (me ? hash_str(me->email) : 0)) | 1;
}
// While it is not known it goes on whoever has a key: so nothing reaches the server that would have to be taken back from there
static bool goes_on(Composer *c) {
    const Addr *missing;
    bool me_not;
    return c->by_itself && !c->d.encrypt && c->about != ABOUT_NOTHING && !only_said(c->about) && (c->about == ABOUT_UNKNOWN || c->about == ABOUT_WITHIN || all_have_keys(c, &missing, &me_not));
}
// isnew: not a draft, nor one that comes back from the outbox or from the disk. How the switch stands there was decided before
void secret_begin(Composer *c, bool isnew) {
    const Email *e = original(c);
    if (!e) return;
    c->by_itself = isnew;
    about_learn(e);
    e = original(c);
    if (!e) { c->about = ABOUT_UNKNOWN, c->d.encrypt |= isnew; return; } // gone in this moment
    c->about = about_secret(e);
    c->about_for = about_state(c, e);
    if (isnew && c->about == ABOUT_UNKNOWN && (!c->d.encrypt || email_seal(e) == SEALED_UNKNOWN)) c->guess = GUESS_LOOKS, c->guess_since = now_s();
    if (goes_on(c)) c->d.encrypt = true; // before the first word is kept or saved
    if (c->d.encrypt && c->d.forward_email > 0 && !c->guess) files_home(c), whole_home(c); // they go inside
}
static void guess_over(Composer *c, int now) {
    const bool looked = c->guess == GUESS_LOOKS;
    c->guess = now;
    if (looked && c->d.encrypt && c->d.forward_email > 0) files_home(c), whole_home(c); // which waited for this
}
// The person has said something about Encrypt, or was told that it is on: from now on it goes off by his hand only (471).
// c->guess says that the program has put it on by itself, and only then may it take it off
void encrypt_chosen(Composer *c) {
    c->by_itself = false;
    if (c->guess) guess_over(c, GUESS_NOT);
}
bool secret_waits(Composer *c) { // sent, and in a moment it may be known
    secret_look(c);
    return c->guess == GUESS_LOOKS;
}
void secret_look(Composer *c) {
    enum { PATIENCE = 8 }; // seconds, for a line that says nothing
    const Identity *me = c->d.encrypt ? letter_identity(c) : NULL;
    if (me) smime_has(me->email, false); // whether his own certificate was withdrawn is looked up now, not only when Send is pressed
    const Email *e = original(c);
    if (!e) { // it was deleted meanwhile: what was known of it stays, and what was not nobody will find out
        if (c->guess == GUESS_LOOKS) guess_over(c, GUESS_STAYS);
        return;
    }
    if (c->d.as_attachment && (c->d.encrypt || c->d.sign) && c->guess != GUESS_LOOKS) whole_home(c), c->dirty = true, e = original(c); // the server would put it beside what is sealed; also when the letter has come back from the disk
    if (!e) return; // the next look sees that it is gone
    u64 now = about_state(c, e);
    if (now != c->about_for) {
        if (c->about == ABOUT_UNKNOWN) about_learn(e), e = original(c); // the words have come, or there is a connection again
        if (!e) return;
        c->about_for = now, c->about = about_secret(e);
    }
    if (c->guess && (c->about == ABOUT_NOTHING || only_said(c->about))) { // now it is known: as if it had been from the start
        c->guess = GUESS_NOT;
        if (c->d.encrypt) encrypt_set(c, false), c->by_itself = true;
    } else if (c->guess && c->about != ABOUT_UNKNOWN) guess_over(c, GUESS_NOT);
    else if (c->guess == GUESS_LOOKS && (!about_looking(e) || now_s() - c->guess_since > PATIENCE)) guess_over(c, GUESS_STAYS);
    if (c->about == ABOUT_NOTHING) return;
    advice_ask(c);
    if (!goes_on(c)) return;
    encrypt_set(c, true); // also when a key was added meanwhile
    if (c->about == ABOUT_UNKNOWN) c->guess = GUESS_STAYS;
}
void secret_sends(Composer *c) { // it is to go now: what is known by now counts, and the files have to be here
    secret_look(c);
    if (c->d.encrypt) encrypt_chosen(c); // sent as a letter to be encrypted: it does not become another one while a key or a passphrase is asked for
    else if (c->guess == GUESS_LOOKS) guess_over(c, GUESS_STAYS);
}
static bool about_own(const Composer *c) { const Email *e = original(c); bool own; return !e || (about_find(e, &own), own); }
static const char *about_words(const Composer *c) {
    return c->about == ABOUT_UNKNOWN ? about_own(c) ? tr("It is not known whether the original letter was encrypted.") : tr("It is not known whether an earlier letter of this conversation was encrypted.")
         : c->about == ABOUT_MISSING ? tr("An earlier letter of this conversation is not in your mailbox, so Fosta cannot tell whether it was encrypted.")
         : c->about == ABOUT_SEALED ? tr("The original letter was encrypted.")
         : c->about == ABOUT_FILE || c->about == ABOUT_WITHIN ? tr("The original letter came with an encrypted file.") : tr("The original letter replies to an encrypted one.");
}
const char *compose_secret_note(const Composer *c) {
    static char text[1200];
    if (c->about == ABOUT_NOTHING || c->sent_at > 0 || c->guess == GUESS_LOOKS) return NULL;
    const Addr *missing;
    bool me_not, all = all_have_keys(c, &missing, &me_not), on = c->d.encrypt;
    if (on && (all || !recipients(c) || (missing && c->advice >= AC_DOUBTFUL))) return NULL; // the last: their keys are offered
    const char *what = about_words(c);
    char then[600];
    if (me_not) snprintf(then, sizeof then, "%s", on ? tr("You have no key: add one in the settings, or turn Encrypt off.") : tr("You have no key yet, so this one goes out unencrypted."));
    else if (missing && c->advice < AC_DOUBTFUL && key_withdrawn(missing->email)) snprintf(then, sizeof then, on ? tr("The certificate of %s was withdrawn: ask for a new one, or turn Encrypt off.") : tr("The certificate of %s was withdrawn, so this one goes out unencrypted."), person_name(missing->email, missing->name));
    else if (missing && c->advice < AC_DOUBTFUL) snprintf(then, sizeof then, on ? tr("%s has no key: ask for it, or turn Encrypt off.") : tr("%s has no key, so this one goes out unencrypted."), person_name(missing->email, missing->name));
    else if (!all && !missing) snprintf(then, sizeof then, "%s", on ? tr("Some use OpenPGP, others S/MIME: write to them separately, or turn Encrypt off.") : tr("Some use OpenPGP, others S/MIME, so this one goes out unencrypted."));
    else snprintf(then, sizeof then, "%s", tr("This one goes out unencrypted."));
    snprintf(text, sizeof text, "%s %s", what, then);
    return text;
}

// ── On and off ──────────────────────────────────────────────────
bool was_out(const Composer *c) {
    bool out = c->went_out || (c->saved_once && !c->d.encrypt && account_get(c->d.account) && (mail_online() || draft_safe(&c->d)));
    for (int i = 0; i < c->d.files.n; i++) out |= c->d.files.v[i].blob && (c->d.files.v[i].path || c->d.files.v[i].data.n); // others were there before this letter
    return out;
}
// What was saved while the letter was still open must not stay on the server, nor what is on its way there. Asked for
// always: that we know of no version does not mean that there is none
void taking_add(Composer *c, int number, const char *mark, int account) {
    if (!number) return;
    vec_push(&c->taking, number);
    vec_push(&c->was, ((Was){xstrdup(mark ? mark : ""), account}));
}
void open_take_back(Composer *c) {
    c->maybe_open |= (c->nameless && !c->d.draft_email) || c->beside; // beside: nobody but the person knows whether the newer one is still wanted
    char *mark = c->d.mark ? xstrdup(c->d.mark) : NULL;
    taking_add(c, draft_take_back(&c->d), mark, c->d.account);
    free(mark);
    c->was_draft = false;
    free(c->links[LINK_SAVED]);
    c->links[LINK_SAVED] = NULL;
}
bool open_reached(const Composer *c) { // the servers that such copies are still on answer: that another account has a connection helps none of them (1052)
    bool all = mail_online();
    for (int i = 0; i < c->was.n; i++) {
        const Account *a = account_get(c->was.v[i].account);
        all &= !a || a->state == ACC_OK;
    }
    return all;
}
static bool lacks_file(const Composer *c) { // one that may be only in there: nobody is told to delete that. That something lies at the path it came from says nothing: it can be another one by now
    bool lacks = false;
    for (int i = 0; i < c->d.files.n; i++) { const OutFile *f = &c->d.files.v[i]; lacks |= !f->data.n && (f->size || f->blob || f->kept) && !mail_kept_there(f->kept); }
    return lacks;
}
const char *open_stays(const Composer *c) {
    return lacks_file(c) ? tr("An unencrypted copy of this letter is still in Drafts, and a file may be only there. Save that file first, then delete the copy.") : tr("An unencrypted copy of this letter is still in Drafts. Delete it there.");
}
const char *open_left(Composer *c) {
    bool refused = false;
    for (int i = c->taking.n - 1; i >= 0; i--) {
        int is = draft_taken(c->taking.v[i]);
        if (is > 0) { free(c->was.v[i].mark); vec_del(&c->was, i); vec_del(&c->taking, i); }
        refused |= is < 0;
    }
    if (c->maybe_open && !lacks_file(c)) return tr("An unencrypted copy of this letter may be in Drafts. Look there, and delete it.");
    if (!c->taking.n && !c->maybe_open) return NULL;
    return refused || c->maybe_open ? open_stays(c)
         : open_reached(c) ? tr("Removing the unencrypted copy from the server")
                         : tr("An unencrypted copy may still be on the server. It will be removed as soon as there is a connection.");
}
void encrypt_set(Composer *c, bool on) {
    Draft *d = &c->d;
    if (d->encrypt == on) return;
    bool out = was_out(c);
    c->by_itself = false;
    c->guess = GUESS_NOT;
    d->encrypt = on;
    if (on) {
        keep_seal(c->num); // first of all: whatever happens next, it does not come back without the switch
        c->said_before = out;
        links_find(c, true); // after a crash: what the server has of it may not have been found yet
        open_take_back(c); // before the letter is kept anew: the order is on the disk first. And before anybody lets go of the names of the files, for it says them
        files_home(c), whole_home(c);
        files_upload(c);
    } else files_upload(c), c->said_before = false;
    c->dirty = true; // it is kept anew, in the other place
    compose_touch(c);
    compose_save(c);
}
// Words of an encrypted letter may stand in this one, and a second after the switch it lies on the server for whoever can look
// there. So it is asked before, and until there is an answer nothing has changed
void encrypt_off(Composer *c) {
    encrypt_chosen(c); // also when the question is answered with no, with Esc, or not yet
    bool whose = !c->quote_gone && !original(c); // it quotes a letter that is no longer here: nobody can tell whether that one was encrypted
    if (c->d.encrypt && ((c->about != ABOUT_NOTHING && c->about != ABOUT_MISSING) || whose)) c->off_ask = true, compose_redraw(c);
    else encrypt_set(c, false);
}
void off_view(Composer *c, UI *ui) {
    if (!c->off_ask) return;
    if (!c->d.encrypt || c->sent_at > 0 || c->sealing) { c->off_ask = false; return; }
    const Theme *t = ui->t;
    const char *text = arena_printf(&ui->frame, "%s%s%s", c->about ? about_words(c) : "", c->about ? " " : "", tr("Without Encrypt this one goes out unencrypted, and a draft of it, with what it quotes, is saved unencrypted on your mail server at once."));
    bool open = true, off = false, keep = false;
    const Choice v[] = {{comp_id(c, "off-keep"), tr("Keep it encrypted"), BTN_PRIMARY}, {comp_id(c, "off-off"), tr("Turn it off"), 0}}; // the safe way is what Enter does
    // Nothing of a warning is cut off
    const float w = MIN(MAX(440, 48 + ui_answers_width(ui, v, 2)), ui->w - 32), in = w - 48, lh = ui_line(ui, 19), hh = ui_line(ui, 24), bh = ui_line(ui, 36);
    const float th = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, in, 0), lh, 0, 0, text, -1);
    const float ah = ui_answers_height(ui, v, 2, in, bh);
    Rect b;
    if (ui_modal_begin(ui, comp_id(c, "off"), &open, w, 24 + hh + 8 + th + 16 + ah + 24, &b)) {
        Rect r = inset(b, 24, 24), head = cut_top(&r, hh);
        ui_text(ui, head, T_HEAD, t->text, -1, tr("Turn Encrypt off?"));
        ui_access(ui, comp_id(c, "off-title"), head, "heading", tr("Turn Encrypt off?"), NULL);
        cut_top(&r, 8);
        Rect said = cut_top(&r, th);
        dl_paragraph(ui->d, ui_type(ui, T_BODY), said, lh, 0, t->text2, text, -1);
        ui_access(ui, comp_id(c, "off-text"), said, "label", text, NULL);
        int said_ = ui_answers(ui, v, 2, cut_bottom(&r, ah), bh);
        keep = !said_;
        off = said_ == 1;
        ui_modal_end(ui);
    }
    if (!off && !keep && open) return;
    c->off_ask = false;
    c->focus_next = 3;
    if (off) encrypt_set(c, false);
    compose_redraw(c);
}
bool advice_take(Composer *c) {
    char **to = everybody(&c->d);
    bool ok = pgp_autocrypt_accept((const char *const *)to);
    for (int i = 0; to[i]; i++) free(to[i]);
    free(to);
    if (c->d.encrypt) encrypt_chosen(c); // and never off
    else encrypt_set(c, ok && can_encrypt(c, NULL));
    compose_touch(c);
    return ok && c->d.encrypt;
}

// ── The question ────────────────────────────────────────────────
void seal_view(Composer *c, UI *ui) {
    if (!c->seal_ask || c->hushed) return;
    const Theme *t = ui->t;
    bool pass = crypt_asks_pass(c->seal_error), open = true, go = false; // the one thing that can be answered here
    const Choice v[] = {{comp_id(c, "seal-no"), tr("Keep writing"), pass ? 0 : BTN_PRIMARY}, {comp_id(c, "seal-yes"), tr("Send"), BTN_PRIMARY | (c->seal_pass.n ? 0 : BTN_DISABLED)}};
    const int n = pass ? 2 : 1;
    const char *title = pass ? tr("Open your key") : tr("The letter was not sent");
    float w = MIN(MAX(420, 48 + ui_answers_width(ui, v, n)), ui->w - 32), ah = ui_answers_height(ui, v, n, w - 48, 36), hh = dl_paragraph(NULL, ui_type(ui, T_HEAD), rect(0, 0, w - 48, 0), 24, 0, 0, title, -1);
    float th = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, w - 48, 0), 19, 8, 0, c->seal_error, -1);
    Rect b;
    if (ui_modal_begin(ui, comp_id(c, "seal"), &open, w, 24 + hh + 8 + th + 16 + (pass ? 48 : 0) + ah + 24, &b)) {
        compose_early(c, ui);
        Rect r = inset(b, 24, 24);
        Rect head = cut_top(&r, hh);
        dl_paragraph(ui->d, ui_type(ui, T_HEAD), head, 24, 0, t->text, title, -1);
        ui_access(ui, comp_id(c, "seal-title"), head, "heading", title, NULL);
        cut_top(&r, 8);
        Rect said = cut_top(&r, th);
        dl_paragraph(ui->d, ui_type(ui, T_BODY), said, 19, 8, t->text2, c->seal_error, -1);
        ui_access(ui, comp_id(c, "seal-text"), said, "label", c->seal_error, NULL);
        cut_top(&r, 16);
        if (pass) {
            Id id = comp_id(c, "seal-pass");
            if (c->seal_new) { c->seal_new = false; ui_focus(ui, id); }
            go = ui_field(ui, id, cut_top(&r, 32), &c->seal_pass, (FieldOpt){.password = true, .placeholder = tr("Passphrase")}) & FIELD_ENTER;
            cut_top(&r, 16);
        }
        int got = ui_answers(ui, v, n, cut_top(&r, ah), 36);
        if (got == 1) go = true;
        question_end(c, ui, &open);
        if (!got) open = false;
    }
    if (go && c->seal_pass.n) {
        c->seal_ask = false, c->ask_since = 0;
        send_try(c, c->check_at);
    } else if (!open) {
        c->seal_ask = false, c->ask_since = 0;
        forget(&c->seal_pass);
        c->focus_next = 3;
    }
}
