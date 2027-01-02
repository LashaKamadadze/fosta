// Encryption keys: the list, making one, and a page for each. Whatever touches
// a secret key takes a while and runs in a thread.
#include "app/prefs.h"
#include "app/shell.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include "pim/pgp_say.h"
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>

typedef enum { DO_MAKE, DO_PASS, DO_EXPIRY, DO_ADDRESS, DO_REVOKE } What;
static struct {
    bool ready;
    KeyInfo keys[64];
    int n;
    bool create, busy;
    const char *error;
    char error_text[768];
    Buf name, email, pass, again;
    // The page of one key
    char open[72];         // its fingerprint, "" for none
    char (*addresses)[256];
    int n_addresses;
    char read_for[72];     // whose addresses those are
    Buf old;               // the passphrase that lets it be changed
    bool new_pass, new_address, ask_revoke, ask_delete;
    int why;
    // A file with an S/MIME key that wants its passphrase
    Buf p12, p12_pass;
    bool p12_ask, p12_busy;
    const char *p12_error;
    char p12_text[768];
    char report[1600];     // what became of the last files, where it is more than that all was taken
    CertInfo *certs;       // those of S/MIME, one's own first
    int n_certs;
    char cert_ask[72];     // one of one's own is to be deleted
    bool cert_asking;
    // Autocrypt
    bool auto_known, auto_send, auto_prefer;
} pg = {.pass.secret = true, .again.secret = true, .old.secret = true, .p12.secret = true, .p12_pass.secret = true};

void pgp_stale(void) { pg.ready = false; }
static const char *text(const Buf *b) { return b->p ? b->p : ""; }
static void forms_close(void) {
    pref_wipe(&pg.pass); pref_wipe(&pg.again); pref_wipe(&pg.old);
    pg.create = pg.new_pass = pg.new_address = false;
    pg.error = NULL;
}
static void key_close(void) {
    forms_close();
    pg.open[0] = pg.read_for[0] = 0;
    free(pg.addresses);
    pg.addresses = NULL;
}
static void cert_next(void);
static void p12_drop(void) {
    pref_wipe(&pg.p12);
    pref_wipe(&pg.p12_pass);
    pg.p12_ask = false;
    pg.p12_error = NULL;
}
void pgp_leave(void) {
    pg.report[0] = 0;
    key_close();
    p12_drop();
    cert_next(); // the others that were chosen with it
    pg.ready = pg.auto_known = false;
}
static void keys_read(void) {
    if (pg.ready) return;
    pg.ready = true;
    pgp_init();
    pg.n = CLAMP(pgp_keys(pg.keys, COUNT(pg.keys)), 0, COUNT(pg.keys));
    pg.read_for[0] = 0;
    free(pg.certs);
    pg.certs = xcalloc(256, sizeof *pg.certs);
    pg.n_certs = CLAMP(smime_certs(pg.certs, 256), 0, 256);
}

// ── Work in a thread ────────────────────────────────────────────
typedef struct { What what; char print[72]; char *pass, *now, *name, *email; i64 expires; int why; bool ok; char err[768]; const void *dirs; } Work; // dirs: see dirs_stay
static void drop_secret(char *s) { if (s) wipe(s, strlen(s)); free(s); }
static void work_done(void *user) {
    static const char *const said[] = {
        [DO_MAKE] = "The key is ready. Send its public half to the people you write to.", [DO_PASS] = "Changed the passphrase",
        [DO_EXPIRY] = "Changed. Send the public key again, so that others know.", [DO_ADDRESS] = "The address is on the key. Send the public key again, so that others know.",
        [DO_REVOKE] = "The key is withdrawn. Send the public key again, so that others know."};
    Work *w = user;
    pg.busy = pg.ready = false;
    if (w->ok) {
        forms_close();
        bool goes, asks; // with every letter, by itself
        pgp_autocrypt_get(&goes, &asks);
        if (app.ui) ui_toast(app.ui, w->what == DO_MAKE && w->err[0] ? w->err : w->what == DO_MAKE && goes ? tr("The key is ready. Its public half goes along with the letters you send.") : tr(said[w->what]), NULL, NULL, NULL);
    } else {
        snprintf(pg.error_text, sizeof pg.error_text, "%s", w->err[0] ? w->err : tr("The key could not be changed."));
        pg.error = pg.error_text;
    }
    free(w->name); free(w->email); free(w);
    if (app.ui) ui_repaint(app.ui);
}
static void *work_run(void *user) {
    Work *w = user;
    dirs_stay(w->dirs);
    switch (w->what) {
    case DO_MAKE: w->ok = pgp_generate(w->name, w->email, w->now, w->err); break;
    case DO_PASS: w->ok = pgp_set_passphrase(w->print, w->pass, w->now, w->err); break;
    case DO_EXPIRY: w->ok = pgp_set_expiry(w->print, w->expires, w->pass, w->err); break;
    case DO_ADDRESS: w->ok = pgp_add_address(w->print, w->name, w->email, w->pass, w->err); break;
    case DO_REVOKE: w->ok = pgp_revoke(w->print, (PgpWhy)w->why, w->pass, w->err); break;
    }
    drop_secret(w->pass);
    drop_secret(w->now);
    w->pass = w->now = NULL;
    loop_post(work_done, w);
    return NULL;
}
static Work *work(What what) {
    Work *w = xcalloc(1, sizeof *w);
    w->what = what;
    snprintf(w->print, sizeof w->print, "%s", pg.open);
    w->pass = pg.old.n ? xstrdup(pg.old.p) : NULL;
    return w;
}
static void work_start(Work *w) {
    pg.busy = true;
    pg.error = NULL;
    pthread_t t;
    w->dirs = dirs_here();
    if (pthread_create(&t, NULL, work_run, w)) work_run(w);
    else pthread_detach(t);
}

// ── In and out ──────────────────────────────────────────────────
void work_post(void (*run)(void *user), void (*done)(void *user), void *user); // reader_data.c
// A key or a certificate that comes or goes: the disk is waited for until that is certain, so another thread does it (1189)
typedef struct { Buf file; char print[72], name[200]; bool cert, key_too, ok, asks; char err[768]; } KeyJob;
static void key_job(void *user) {
    KeyJob *j = user;
    if (j->file.n) j->ok = pgp_import(j->file.p, j->file.n, j->err);
    else j->ok = j->cert ? smime_delete(j->print, j->key_too) : pgp_delete(j->print);
    if (!j->cert || j->ok || j->key_too) return;
    CertInfo *now = xcalloc(256, sizeof *now); // another program has brought its private key meanwhile: then it is asked
    for (int k = 0, n = MIN(smime_certs(now, 256), 256); k < n; k++) j->asks |= now[k].secret && !strcmp(now[k].fingerprint, j->print);
    free(now);
}
static void key_job_done(void *user) {
    KeyJob *j = user;
    if (j->asks) snprintf(pg.cert_ask, sizeof pg.cert_ask, "%s", j->print), pg.cert_asking = true;
    else if (j->cert && !j->ok) shell_error(tr("The certificate could not be deleted. Check that the data folder can be written to."));
    const char *say = j->file.n ? j->ok ? tr("Added the key") : j->err[0] ? tr(j->err) : tr("There is no OpenPGP key in this. It begins with -----BEGIN PGP.")
        : !j->cert && !j->ok ? tr("The key could not be deleted. Check that the data folder can be written to.") : NULL;
    char gone[400];
    if (j->cert && j->ok && !j->key_too) snprintf(gone, sizeof gone, tr("Deleted the certificate of %s"), j->name), say = gone;
    if (say && app.ui) ui_toast(app.ui, say, NULL, NULL, NULL);
    if (j->file.n && j->err[0]) crypt_say(pg.report + strlen(pg.report), sizeof pg.report - strlen(pg.report), "%s%s", pg.report[0] ? "\n" : "", j->err); // a message at the foot goes away, and may be cut
    pg.ready = false;
    pref_wipe(&j->file);
    buf_free(&j->file);
    free(j);
    if (app.ui) ui_repaint(app.ui);
}
static void key_goes(const char *print, bool cert, bool key_too, const char *name) {
    KeyJob *j = xcalloc(1, sizeof *j);
    j->cert = cert, j->key_too = key_too;
    snprintf(j->print, sizeof j->print, "%s", print);
    snprintf(j->name, sizeof j->name, "%s", name);
    work_post(key_job, key_job_done, j);
}
static void import_bytes(const void *p, size_t n) {
    if (n <= 20 || n >= 1 << 20 || !memmem(p, n, "-----BEGIN PGP", 14)) { if (app.ui) ui_toast(app.ui, tr("There is no OpenPGP key in this. It begins with -----BEGIN PGP."), NULL, NULL, NULL); return; }
    KeyJob *j = xcalloc(1, sizeof *j);
    j->file.secret = true;
    buf_add(&j->file, p, n);
    work_post(key_job, key_job_done, j);
}
// S/MIME: a file from whoever issued it. Tried without a passphrase first
typedef struct { Buf file; char *pass; const void *dirs; bool ok; char err[768]; } Cert;
enum { KEY_MOST = 4 << 20 };
static const void *cert_dirs; // where they were chosen: see KeyFiles
static Vec(Buf) cert_files; // several were chosen at once: one after the other, for each may ask for its passphrase
static bool cert_several;  // then what is wrong with one stays to be read, for the word about the next one comes at once
static bool cert_start(const Buf *file, const char *pass);
static void cert_bad(const char *why) {
    if (app.ui) ui_toast(app.ui, why, NULL, NULL, NULL);
    if (cert_several) crypt_say(pg.report + strlen(pg.report), sizeof pg.report - strlen(pg.report), "%s%s", pg.report[0] ? "\n" : "", why);
}
static void cert_next(void) {
    while (!pg.p12_busy && !pg.p12_ask && cert_files.n) {
        Buf b = cert_files.v[0];
        vec_del(&cert_files, 0);
        if (!cert_files.n) vec_free(&cert_files);
        if (cert_dirs == dirs_here() && !cert_start(&b, NULL)) cert_bad(tr("There is no key or certificate in this file."));
        pref_wipe(&b), buf_free(&b);
    }
}
static void cert_done(void *user) {
    Cert *c = user;
    pg.p12_busy = false;
    if (c->ok) {
        p12_drop();
        pg.ready = false;
        if (app.ui) ui_toast(app.ui, c->err[0] ? c->err : tr("Added the certificate"), NULL, NULL, NULL); // added, and there is something to say about it
    } else if (crypt_asks_pass(c->err)) { // the first try only finds out that there is one
        bool asked = pg.p12_ask;
        pref_wipe(&pg.p12);
        buf_add(&pg.p12, c->file.p, c->file.n);
        pg.p12_ask = true;
        snprintf(pg.p12_text, sizeof pg.p12_text, "%s", c->err);
        pg.p12_error = asked || c->pass ? pg.p12_text : NULL;
    } else cert_bad(c->err[0] ? tr(c->err) : tr("There is no key or certificate in this file."));
    drop_secret(c->pass);
    pref_wipe(&c->file);
    buf_free(&c->file);
    free(c);
    cert_next();
    if (app.ui) ui_repaint(app.ui);
}
static void *cert_run(void *user) {
    Cert *c = user;
    dirs_stay(c->dirs);
    c->ok = smime_import((const u8 *)c->file.p, c->file.n, c->pass, c->err);
    loop_post(cert_done, c);
    return NULL;
}
static bool cert_start(const Buf *file, const char *pass) { // false: it cannot be one
    if (pg.p12_busy || !file->n || file->n > KEY_MOST) return false;
    Cert *c = xcalloc(1, sizeof *c);
    c->file.secret = true;
    buf_add(&c->file, file->p, file->n);
    c->pass = pass ? xstrdup(pass) : NULL;
    pg.p12_busy = true;
    pthread_t t;
    c->dirs = dirs_here();
    if (pthread_create(&t, NULL, cert_run, c)) cert_run(c);
    else pthread_detach(t);
    return true;
}
typedef struct { Vec(char *) paths; Vec(Buf) got; const void *dirs; } KeyFiles; // dirs: where they were chosen. What was for the demo does not get among the keys of the person
static void key_files_read(void *user) {
    KeyFiles *k = user;
    const bool here = k->dirs == dirs_here();
    if (here) pg.report[0] = 0, cert_several = k->got.n > 1, cert_dirs = k->dirs;
    for (int i = 0; i < k->got.n; i++) {
        Buf b = k->got.v[i];
        if (!here) { pref_wipe(&b), buf_free(&b); continue; }
        if (b.n && !memmem(b.p, MIN(b.n, 1 << 20), "-----BEGIN PGP", 14)) { vec_push(&cert_files, b); continue; }
        if (b.n) import_bytes(b.p, b.n); else cert_bad(tr("This file could not be read."));
        pref_wipe(&b), buf_free(&b);
    }
    cert_next();
    for (int i = 0; i < k->paths.n; i++) free(k->paths.v[i]);
    vec_free(&k->paths), vec_free(&k->got), free(k);
}
static void *key_files_run(void *user) { // where the person has chosen them, perhaps in a network folder that does not answer
    KeyFiles *k = user;
    for (int i = 0; i < k->paths.n; i++) {
        Buf b = {.secret = true};
        struct stat st; // no key is larger, and several large files chosen by mistake would not fit into the memory
        if (stat(k->paths.v[i], &st) || st.st_size > KEY_MOST || !read_file(k->paths.v[i], &b)) b.n = 0;
        vec_push(&k->got, b);
    }
    loop_post(key_files_read, k);
    return NULL;
}
static void import_paths(char **paths, int n, void *user) {
    (void)user;
    if (!files_given(n)) return;
    KeyFiles *k = xcalloc(1, sizeof *k);
    k->dirs = dirs_here();
    for (int i = 0; i < n; i++) vec_push(&k->paths, xstrdup(paths[i]));
    loop_thread(key_files_run, k);
}
static void auto_unsaved(void) { if (app.ui) ui_toast(app.ui, tr("This could not be saved, so it holds only until Fosta closes. Check that there is room on the disk."), NULL, NULL, NULL); }
static void import_clip(const char *mime, const void *data, size_t size, void *user) {
    (void)mime, (void)user;
    pg.report[0] = 0;
    import_bytes(data ? data : "", size);
}
typedef enum { OUT_PUBLIC, OUT_SECRET, OUT_REVOCATION } Out;
typedef struct { char print[72]; Out out; } Export;
static bool export_text(const char *print, Out out, Buf *b) { return out == OUT_REVOCATION ? pgp_revocation(print, b) : pgp_export(print, out == OUT_SECRET, b); }
static void exported(void *user, int why) {
    (void)user;
    if (app.ui) ui_toast(app.ui, !why ? tr("Saved") : tr("The file could not be written. Choose another folder."), NULL, NULL, NULL);
}
static void export_path(const char *path, void *user) {
    Export *x = user;
    Buf b = {.secret = x->out != OUT_PUBLIC};
    if (path && export_text(x->print, x->out, &b)) loop_save(path, &b, x->out == OUT_PUBLIC ? 0644 : 0600, exported, NULL), saving_watch();
    else if (path) exported(NULL, 1);
    buf_free(&b);
    free(x);
}
static void export_key(const KeyInfo *k, Out out) {
    Export *x = xcalloc(1, sizeof *x);
    x->out = out;
    snprintf(x->print, sizeof x->print, "%s", k->fingerprint);
    const char *at = strchr(k->name, '<');
    char file[128];
    snprintf(file, sizeof file, "%.80s%s.asc", at ? at + 1 : k->name, out == OUT_SECRET ? " secret" : out == OUT_REVOCATION ? " withdrawal" : "");
    for (char *c = file; *c; c++) if (*c == '/' || *c == '>') *c = '-';
    portal_save_file(file, export_path, x);
}

// ── The page of one key ─────────────────────────────────────────
static const char *key_life(const KeyInfo *k) {
    UI *ui = app.ui;
    char when[64] = "";
    if (k->unsure) return tr("not used, for whether it was withdrawn could not be read from the disk");
    if (k->revoked) return tr("withdrawn");
    if (!k->expires) return k->expired ? tr("expired") : tr("never expires");
    time_exact(when, sizeof when, k->expires);
    if (strrchr(when, ',')) *strrchr(when, ',') = 0; // the day is enough
    return arena_printf(&ui->frame, k->expired ? tr("expired on %s") : tr("good until %s"), when);
}
static const char *spaced(const char *print) {
    Buf b = {0};
    for (int i = 0; print[i]; i++) { if (i && i % 4 == 0) buf_ch(&b, ' '); buf_ch(&b, print[i]); }
    const char *s = arena_strndup(&app.ui->frame, b.p ? b.p : "", b.n);
    buf_free(&b);
    return s;
}
bool pgp_page(void) {
    UI *ui = app.ui;
    if (!pg.open[0] || pf.needle) return false;
    keys_read();
    const KeyInfo *k = NULL;
    for (int i = 0; i < pg.n; i++) if (!strcmp(pg.keys[i].fingerprint, pg.open)) k = &pg.keys[i];
    if (!k || pref_back(k->name)) { key_close(); return false; }
    if (strcmp(pg.read_for, k->fingerprint)) {
        memcpy(pg.read_for, k->fingerprint, sizeof pg.read_for);
        if (!pg.addresses) pg.addresses = xcalloc(16, sizeof *pg.addresses);
        pg.n_addresses = CLAMP(pgp_addresses(k->fingerprint, pg.addresses, 16), 0, 16);
    }
    bool alive = k->secret && !k->revoked, idle = !pg.busy;
    pref_note(k->secret ? "This is your key. Letters that others encrypt with its public half can be read only with the secret half on this computer."
                        : k->unconfirmed ? "This key came with a letter. To be sure that it belongs to this person, compare the fingerprint over the phone."
                        : "The public key of someone else. To be sure whose it is, compare the fingerprint over the phone.");
    pf.first = true;
    Rect r;
    if (pref_row("Fingerprint", spaced(k->fingerprint), NULL, 32, &r) && ui_icon_button(ui, ID("print-copy"), r, IC_COPY, tr("Copy the fingerprint"), BTN_QUIET)) {
        clip_set(&(ClipItem){"text/plain;charset=utf-8", k->fingerprint, strlen(k->fingerprint)}, 1);
        ui_toast(ui, tr("Copied"), NULL, NULL, NULL);
    }
    const char *copy = tr("Copy"), *save = tr("Save");
    float cw = ui_button_width(ui, IC_NONE, copy, 0), sw = ui_button_width(ui, IC_NONE, save, 0);
    if (pref_row("Public key", "Give it to everyone who should be able to write to you in secret.", NULL, cw + sw + 8, &r)) {
        if (ui_button(ui, ID("public-copy"), rect(r.x, r.y, cw, 32), IC_NONE, copy, 0)) {
            Buf b = {0};
            if (pgp_export(k->fingerprint, false, &b)) { clip_set(&(ClipItem){"text/plain;charset=utf-8", b.p, b.n}, 1); ui_toast(ui, tr("Copied"), NULL, NULL, NULL); }
            buf_free(&b);
        }
        if (ui_button(ui, ID("public-save"), rect(r.x + cw + 8, r.y, sw, 32), IC_NONE, save, 0)) export_key(k, OUT_PUBLIC);
    }
    pref_section("Addresses", NULL);
    for (int i = 0; i < pg.n_addresses; i++) pref_row_as(NAMED, pg.addresses[i], NULL, NULL, 0, NULL);
    if (alive) {
        pref_section("Change this key", k->locked ? "Enter its passphrase first." : NULL);
        int f = 0;
        if (k->locked) pref_password("Passphrase", NULL, ID("key-old"), &pg.old, &f);
        bool may = idle && (!k->locked || pg.old.n);
        int off = may ? 0 : BTN_DISABLED;
        if (f & FIELD_CHANGED) pg.error = NULL;
        pref_error(pg.error);
        // Until when
        static const int years[] = {-1, 1, 2, 5, 0};
        const char *terms[] = {key_life(k), tr("1 year from now"), tr("2 years from now"), tr("5 years from now"), tr("Never expires")};
        int term = 0;
        if (pref_row("Good until", "A key that ends by itself does no harm when it is lost. The end can be moved at any time.", NULL, pref_width(terms, 5), &r)) {
            if (!may) ui_button(ui, ID("term-off"), r, IC_NONE, terms[0], BTN_DISABLED | BTN_LEFT_ALIGN);
            else if (ui_select(ui, ID("term"), r, terms, COUNT(terms), &term) && term > 0) {
                Work *w = work(DO_EXPIRY);
                w->expires = years[term] ? (i64)time(NULL) + (i64)years[term] * 31556952 : 0;
                work_start(w);
            }
            ui_access(ui, may ? ID("term") : ID("term-off"), r, "combobox", tr("Good until"), terms[0]);
        }
        if (pg.new_address) {
            float w = MIN(280, pf.w);
            f = pref_text("Name", NULL, NULL, &pg.name, "Your name", w) | pref_text("Address", NULL, NULL, &pg.email, "name@example.com", w);
            bool cancel, go = pref_form("Add the address", may, &cancel) || (f & FIELD_ENTER && may);
            if (cancel) pg.new_address = false;
            else if (go && !addr_valid(text(&pg.email))) pg.error = "An address looks like this: name@example.com.";
            else if (go) { Work *x = work(DO_ADDRESS); x->name = xstrdup(text(&pg.name)); x->email = xstrdup(pg.email.p); work_start(x); }
        } else if (pref_button("Another address", "When you use the same key with several addresses.", NULL, IC_PLUS, "Add", off)) {
            pg.new_address = true; pg.new_pass = false;
            pref_wipe(&pg.email);
        }
        if (pg.new_pass) {
            f = 0;
            pref_password("New passphrase", k->locked ? "Nobody can bring it back for you. Leave it empty, and whoever uses this computer can read with the key." : "Nobody can bring it back for you.", ID("key-new"), &pg.pass, &f);
            pref_password("The same again", NULL, ID("key-new-again"), &pg.again, &f);
            bool cancel, go = pref_form(k->locked && !pg.pass.n && !pg.again.n ? "Remove the passphrase" : "Change the passphrase", may, &cancel) || (f & FIELD_ENTER && may);
            if (cancel) { pg.new_pass = false; pref_wipe(&pg.pass); pref_wipe(&pg.again); }
            else if (go && !str_eq(text(&pg.pass), text(&pg.again))) pg.error = "The two passphrases differ.";
            else if (go && pg.pass.n < 6 && (pg.pass.n || !k->locked)) pg.error = "Use at least six characters.";
            else if (go) { Work *x = work(DO_PASS); x->now = pg.pass.n ? xstrdup(pg.pass.p) : NULL; work_start(x); }
        } else if (pref_button("Passphrase", NULL, NULL, IC_KEY, k->locked ? "Change" : "Set", off)) {
            pg.new_pass = true; pg.new_address = false;
            ui_focus(ui, ID("key-new"));
        }
        pref_section("In case it is lost", NULL);
        if (pref_button("Backup of the whole key", "Keep the file where nobody else gets at it. With it and the passphrase all your letters can be read.", NULL, IC_DOWNLOAD, "Save", 0)) export_key(k, OUT_SECRET);
        if (pref_button("Withdrawal certificate", "Lets you withdraw the key even when the key itself is gone. Print it, or keep it on a stick.", NULL, IC_DOWNLOAD, "Save", 0)) export_key(k, OUT_REVOCATION);
        static const char *const reasons[] = {"I have a new key", "Someone else may have it", "I no longer use it"};
        const char *shown[] = {tr(reasons[0]), tr(reasons[1]), tr(reasons[2])};
        pref_section("Withdraw it", "Tells everyone who gets the public key again not to use it any more. This cannot be undone. Old letters can still be opened.");
        if (pref_row("Reason", NULL, NULL, pref_width(shown, 3), &r)) {
            ui_select(ui, ID("why"), r, shown, 3, &pg.why);
            ui_access(ui, ID("why"), r, "combobox", tr("Reason"), shown[pg.why]);
        }
        if (pref_button("Withdraw this key", NULL, NULL, IC_BLOCK, "Withdraw", BTN_DANGER | (idle ? 0 : BTN_DISABLED))) pg.ask_revoke = true;
    } else if (k->secret && pref_button("Backup of the whole key", "Old letters can be opened only with it.", NULL, IC_DOWNLOAD, "Save", 0)) export_key(k, OUT_SECRET);
    pref_gap(12);
    if (pref_button("Delete this key", k->secret ? "Letters encrypted for it can then never be read again." : "Letters to this person can no longer be encrypted.", NULL, IC_TRASH, "Delete", BTN_DANGER | (idle ? 0 : BTN_DISABLED))) pg.ask_delete = true;
    if (ui_confirm(ui, ID("revoke-ask"), &pg.ask_revoke, tr("Withdraw this key for good?"), tr("From then on nobody should encrypt with it. This cannot be undone."), tr("Withdraw"), true) == 1) {
        Work *w = work(DO_REVOKE);
        w->why = pg.why + 1;
        work_start(w);
    }
    const char *q = arena_printf(&ui->frame, tr("Delete the key of %s?"), k->name);
    const char *why = k->secret ? tr("This is your secret key. Without it, letters encrypted for you can never be read again.") : tr("You can no longer encrypt letters to this person.");
    if (ui_confirm(ui, ID("key-ask"), &pg.ask_delete, q, why, tr("Delete"), true) == 1) {
        key_goes(k->fingerprint, false, true, "");
        key_close();
        pg.ready = false;
    }
    return true;
}

// ── On the privacy page ─────────────────────────────────────────
static void create_form(void) {
    UI *ui = app.ui;
    int f = 0;
    float w = MIN(280, pf.w);
    f |= pref_text("Name", NULL, NULL, &pg.name, "Your name", w);
    f |= pref_text("Address", NULL, NULL, &pg.email, "name@example.com", w);
    pref_password("Passphrase", "Asked for when a letter is opened or signed. Nobody can bring it back for you.", ID("key-pass"), &pg.pass, &f);
    pref_password("The same again", NULL, ID("key-again"), &pg.again, &f);
    if (f & FIELD_CHANGED) pg.error = NULL;
    pref_error(pg.error);
    bool cancel, go = pref_form(pg.busy ? "Making the key" : "Create the key", !pg.busy, &cancel) || f & FIELD_ENTER;
    if (cancel) { forms_close(); return; }
    if (!go || pg.busy) return;
    if (!addr_valid(text(&pg.email))) pg.error = "Write the address this key is for.";
    else if (!str_eq(text(&pg.pass), text(&pg.again))) pg.error = "The two passphrases differ.";
    else if (pg.pass.n < 6) pg.error = "Use at least six characters.";
    else {
        Work *x = work(DO_MAKE);
        x->name = xstrdup(text(&pg.name));
        x->email = xstrdup(pg.email.p);
        x->now = xstrdup(pg.pass.p);
        work_start(x);
    }
}
static void certs_section(void) {
    UI *ui = app.ui;
    if (!pg.n_certs) return;
    pref_section("S/MIME certificates", "The other way to sign and encrypt, common at companies and offices. An authority vouches for each of them. Those of other people come with the letters they sign.");
    for (int i = 0; i < pg.n_certs; i++) {
        const CertInfo *c = &pg.certs[i];
        char when[64];
        time_exact(when, sizeof when, c->until);
        if (strrchr(when, ',')) *strrchr(when, ',') = 0;
        if (c->withdrawn) cert_show_day(when, c->withdrawn);
        const char *life = c->withdrawn ? arena_printf(&ui->frame, tr("withdrawn by its issuer on %s"), when) : c->from > (i64)time(NULL) ? tr("not valid yet") : arena_printf(&ui->frame, c->expired ? tr("expired on %s") : tr("good until %s"), when);
        const char *whose = c->secret ? tr("Your certificate") : *c->name ? c->email : "", *by = *c->issuer ? arena_printf(&ui->frame, tr("issued by %s"), c->issuer) : "";
        const char *hint = arena_printf(&ui->frame, "%s%s%s%s%s", whose, *whose ? ", " : "", by, *by ? ", " : "", life);
        const char *name = c->secret && *c->email ? c->email : *c->name ? c->name : c->email;
        ui_push_id(ui, ID("cert-%s", c->fingerprint));
        bool drop = pref_button_as(NAMED, name, hint, "smime certificate authority delete", IC_TRASH, "Delete", 0);
        ui_pop_id(ui);
        if (!drop) continue;
        if (c->secret) { snprintf(pg.cert_ask, sizeof pg.cert_ask, "%s", c->fingerprint); pg.cert_asking = true; }
        else key_goes(c->fingerprint, true, false, name);
    }
    const char *who = "";
    for (int i = 0; i < pg.n_certs; i++) if (!strcmp(pg.certs[i].fingerprint, pg.cert_ask)) who = pg.certs[i].email;
    if (ui_confirm(ui, ID("cert-delete"), &pg.cert_asking, arena_printf(&ui->frame, tr("Delete your certificate for %s?"), who),
                   tr("Its private key goes too, and nobody can bring it back. Letters encrypted for it can then never be read again on this computer, the old ones included, unless you still have the file it came from."), tr("Delete"), true) == 1) {
        key_goes(pg.cert_ask, true, true, "");
        pg.cert_ask[0] = 0;
    }
}
void pgp_section(void) {
    UI *ui = app.ui;
    keys_read();
    pref_section("Encryption keys", "With OpenPGP only the two of you can read a letter. You need the public key of the other person, and they need yours.");
    if (pg.create && !pf.needle) { create_form(); return; }
    bool mine = false;
    for (int i = 0; i < pg.n; i++) {
        const KeyInfo *k = &pg.keys[i];
        mine |= k->secret && !k->expired;
        const char *hint = arena_printf(&ui->frame, "%s, %s", k->secret ? tr("Your key") : k->unconfirmed ? tr("Came with a letter") : tr("Public key"), key_life(k));
        ui_push_id(ui, ID("key-%s", k->fingerprint));
        if (pref_button_as(NAMED, k->name, hint, "openpgp gpg encryption key passphrase export delete revoke expiry", IC_NONE, "Open", 0)) {
            if (pf.needle) settings_open(PAGE_PRIVACY);
            forms_close();
            snprintf(pg.open, sizeof pg.open, "%s", k->fingerprint);
        }
        ui_pop_id(ui);
    }
    if (pref_button("Create a key", NULL, "openpgp gpg generate new encryption", IC_KEY, "Create", 0)) {
        if (pf.needle) settings_open(PAGE_PRIVACY);
        forms_close();
        pg.create = true;
        Account *a = pref_own_at(0);
        pref_wipe(&pg.name); pref_wipe(&pg.email);
        if (a) {
            buf_str(&pg.name, a->identities.n && a->identities.v[0].name ? a->identities.v[0].name : a->name ? a->name : "");
            buf_str(&pg.email, a->email);
        }
    }
    Rect r;
    float top = pf.y;
    const char *file = tr("From a file"), *paste = tr("Paste");
    float fw = ui_button_width(ui, IC_NONE, file, 0), pw = ui_button_width(ui, IC_NONE, paste, 0);
    if (pref_row("Add a key you have", "OpenPGP as text or .asc; S/MIME as .p12, .pfx, .pem or .crt.", "openpgp gpg smime certificate p12 pfx pem import public encryption", fw + pw + 8, &r)) {
        if (ui_button(ui, ID("key-paste"), rect(r.x, r.y, pw, 32), IC_NONE, paste, 0)) clip_get((const char *const[]){"text/plain*", "application/pgp-keys", NULL}, import_clip, NULL);
        if (ui_button(ui, ID("key-file"), rect(r.x + pw + 8, r.y, fw, 32), IC_NONE, file, 0)) portal_open_files(true, import_paths, NULL);
    }
    pref_drop(top, import_paths);
    if (pg.report[0] && !pf.needle) {
        const float from = pf.y;
        pref_error(pg.report);
        ui_access(ui, ID("key-report"), rect(pf.x, from, pf.w, pf.y - from), "label", pg.report, NULL);
    }
    if (pg.p12_ask && !pf.needle) {
        int f = 0;
        pref_password("Passphrase of the file", "Whoever gave you the file also gave you this.", ID("p12-pass"), &pg.p12_pass, &f);
        if (f & FIELD_CHANGED) pg.p12_error = NULL;
        pref_error(pg.p12_error);
        bool cancel, go = pref_form(pg.p12_busy ? "Opening the file" : "Open the file", !pg.p12_busy && pg.p12_pass.n, &cancel) || f & FIELD_ENTER;
        if (cancel) p12_drop(), cert_next();
        else if (go && pg.p12_pass.n) cert_start(&pg.p12, pg.p12_pass.p);
    }
    if (!mine) { certs_section(); return; }
    if (!pg.auto_known) { pgp_autocrypt_get(&pg.auto_send, &pg.auto_prefer); pg.auto_known = true; }
    bool changed = false;
    changed |= pref_toggle("Put my public key into letters", "Programs that understand Autocrypt can then answer encrypted by themselves.", "autocrypt openpgp public key", &pg.auto_send);
    if (pg.auto_send) changed |= pref_toggle("Ask others to encrypt", "Their programs then encrypt to you whenever they can.", "autocrypt openpgp prefer mutual", &pg.auto_prefer);
    if (changed) pgp_autocrypt_set(pg.auto_send, pg.auto_prefer, auto_unsaved);
    certs_section();
}
