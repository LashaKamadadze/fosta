// uses: app/[a-l]*.c app/[n-r]*.c app/s[ce]*.c app/sharing.c app/she*.c app/si*.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// Answers typed into a notification: whatever has happened meanwhile, the words are sent or stand in an open letter.
#include "sys/sys.h"
static struct { char title[320], body[768]; const Image *icon; char actions[200]; } told; // the last notification
static int test_notify(const Note *n, void (*fn)(const char *action, const char *token, const char *reply, void *user), void *user) {
    (void)fn, (void)user;
    snprintf(told.title, sizeof told.title, "%s", n->title);
    snprintf(told.body, sizeof told.body, "%s", n->body ? n->body : "");
    told.icon = n->icon;
    told.actions[0] = 0;
    for (int i = 0; n->actions && n->actions[i]; i++) strncat(told.actions, n->actions[i], sizeof told.actions - strlen(told.actions) - 1);
    return 7;
}
static int closed[64], closes;
static void test_notify_close(int id) { closed[closes++ % 64] = id; }
static bool test_notify_there(int id) { return id; }
#define notify test_notify
#define notify_close test_notify_close
#define notify_there test_notify_there
#include "app/shared.c"
#include "app/prefs.h"
#include "app/contacts.h"
#include "mail/engine.h"
#include "steady.h"
#include <unistd.h>
static void lock_got(void *to, int why) { *(int *)to = why; }
static bool set_lock(const char *pass) { int why = -1; lock_set(pass, lock_got, &why); return !why; } // alone it is written at once

static int bad;
#define CHECK(c) do { if (!(c)) bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #c); } while (0)

#define SOON(c) do { for (double end_ = now_s() + STEADY; !(c) && now_s() < end_;) run(.02); CHECK(c); } while (0) // however busy the machine is
static void run(double seconds) {
    live(seconds);
}
static int inbox_letter(void) { // one that somebody else wrote
    Query q = {.box = SMART_ALL_INBOXES};
    List l = mail_list(&q);
    for (int i = 0; i < l.n; i++) {
        Email *e = email_get(l.v[i]);
        if (e && e->from.n && !(e->flags & F_DRAFT)) return e->id;
    }
    return 0;
}
void email_told(int id, bool ok);
void account_say(Account *a, const char *what);
void win_emit(Window *w, const Event *e);
extern i64 clock_shift;    // mail/model.h: the model's clock, for tests
void times_check(void);
static int letter_named(const char *subject, bool mine) {
    Query q = {.box = SMART_ALL_MAIL};
    List l = mail_list(&q);
    for (int i = 0; i < l.n; i++) {
        Email *e = email_get(l.v[i]);
        if (e && e->from.n && str_eq(e->subject, subject) && str_ieq(e->from.v[0].email, account_get(e->account)->email) == mine) return e->id;
    }
    return 0;
}
static bool in_inbox(int id) {
    Email *e = email_get(id);
    for (int i = 0; e && i < e->boxes.n; i++) if (box_get(e->boxes.v[i])->role == ROLE_INBOX) return true;
    return false;
}
static void send_reminding(const char *to, const char *subject) { // "Remind me if nobody replies", as the composer does it
    Draft d = {.account = account_first()->id, .subject = xstrdup(subject), .html = xstrdup("<p>Well?</p>"), .remind_at = (i64)time(NULL) + 86400};
    addrs_parse(to, &d.to);
    CHECK(mail_send(&d, 0));
    draft_free(&d);
}
static bool open_with(const char *words, const char *to) {
    if (app.composers.n != 1) return false;
    Composer *c = app.composers.v[0];
    letter_collect(c);
    return c->d.html && strstr(c->d.html, words) && (!to || (c->d.to.n && str_eq(c->d.to.v[0].email, to)));
}
static void here(int id) { // its words have come
    email_get(id)->body = BODY_READY;
    email_told(id, true);
    run(.1);
}
static void put_away(void) {
    while (app.composers.n) compose_leave(app.composers.v[0], false), run(.05);
}

// By hand, as a person does it
static bool press(const char *name, const char *role) {
    Rect r;
    for (double end = now_s() + STEADY; !ui_access_find(app.ui, name, role, &r);) { if (now_s() > end) return false; run(.02); }
    const float x = r.x + r.w / 2, y = r.y + r.h / 2;
    headless_event(app.win, &(Event){.type = EV_MOTION, .x = x, .y = y});
    run(.05);
    for (int down = 1; down >= 0; down--) headless_event(app.win, &(Event){.type = EV_BUTTON, .x = x, .y = y, .button = BTN_LEFT, .down = down, .clicks = 1});
    run(.15);
    return true;
}
static void type(const char *words) {
    for (const char *c = words; *c; c++) {
        headless_event(app.win, &(Event){.type = EV_KEY, .key = *c, .down = true});
        headless_event(app.win, &(Event){.type = EV_TEXT, .text = (char[]){*c, 0}});
    }
    run(.1);
}
static bool shows(const char *name) { return ui_access_find(app.ui, name, NULL, &(Rect){0}); }
static bool dialog_says(const char *title, const char *words) {
    int n;
    const AccessNode *v = ui_access_nodes(app.ui, &n);
    for (int i = 0; i < n; i++) if (str_eq(v[i].role, "dialog") && str_eq(v[i].name, title)) return v[i].value && str_eq(v[i].value, words);
    return false;
}
static bool stands_in(const char *name, const char *words) { // a field
    int n;
    const AccessNode *v = ui_access_nodes(app.ui, &n);
    for (int i = 0; i < n; i++) if (str_eq(v[i].role, "text") && str_eq(v[i].name, name)) return v[i].value && str_eq(v[i].value, words);
    return false;
}
static bool in(const Contact *group, int id) { for (int i = 0; i < group->members.n; i++) if (group->members.v[i] == id) return true; return false; }
static Contact *put_in_book(const char *jid, const char *name, bool group) { // by another computer
    Contact *c = model_contact(account_first()->id, jid);
    free(c->name), c->name = xstrdup(name), c->is_group = group;
    free(c->card), c->card = NULL; // as contact_clear does
    model_changed(CH_CONTACTS);
    return c;
}
// A contact is open in its form, and another computer is at work: what was not touched here is not changed by "Save"
static void card_form(void) {
    contacts_show(put_in_book("form-1", "Form Person", false)->id);
    const int id = put_in_book("form-1", "Form Person", false)->id;
    Contact *choir = put_in_book("form-g1", "Form choir", true), *club = put_in_book("form-g2", "Form club", true), *band = put_in_book("form-g3", "Form band", true);
    const int g[] = {choir->id, club->id, band->id};
    run(.1);
    vec_push(&band->members, id);
    contact_editor_open(id, NULL, NULL);
    run(.2);
    CHECK(press("Form club", "button")); // into this one, here
    vec_push(&contact_get(g[0])->members, id); // and into and out of the others, there (860)
    contact_get(g[2])->members.n = 0;
    CHECK(press("Save", "button"));
    SOON(!contact_editor_unsaved() && in(contact_get(g[1]), id));
    CHECK(in(contact_get(g[0]), id) && !in(contact_get(g[2]), id));
    // The same when the contact itself has changed there too, and the form has followed
    contact_editor_open(id, NULL, NULL);
    run(.2);
    CHECK(press("Form club", "button"));
    contact_get(g[0])->members.n = 0;
    vec_push(&contact_get(g[2])->members, id);
    put_in_book("form-1", "Form Personage", false);
    run(.2);
    CHECK(press("Save", "button"));
    SOON(!contact_editor_unsaved() && !in(contact_get(g[1]), id));
    CHECK(!in(contact_get(g[0]), id) && in(contact_get(g[2]), id) && str_eq(contact_get(id)->name, "Form Personage"));
    // A birthday that nobody would type here stays as it is, and is no reason not to save (861)
    static const int DAYS[] = {19900230, 850504, 120504, 21900524};
    for (int i = 0; i < COUNT(DAYS); i++) {
        put_in_book("form-1", "Form Person", false)->birthday = DAYS[i];
        contact_editor_open(id, NULL, NULL);
        run(.2);
        CHECK(press("Birthday", "text") && press("Company", "text"));
        type("Post");
        CHECK(press("Save", "button"));
        run(.2);
        const Contact *c = contact_get(id);
        CHECK(c->birthday == DAYS[i] && c->company && str_starts(c->company, "Post"));
        contact_form_shut();
        free(put_in_book("form-1", "Form Person", false)->company), contact_get(id)->company = NULL;
    }
    contact_get(id)->birthday = 0;
    // "Save" while a photo is being read, and it is fitted into the stamp: what comes meanwhile stays (868)
    char path[] = "/tmp/fosta-stamp-XXXXXX.png", uri[80];
    Buf png = {0};
    Image *im = image_new(2400, 2880); // so large that it is still being read when "Save" is pressed
    for (int i = 0; i < 2400 * 2880; i++) im->px[i] = 0xFF2040C0 ^ (u32)(i * 7 & 31);
    png_encode(im->px, 2400, 2880, 2400, &png);
    image_free(im);
    CHECK(close(mkstemps(path, 4)) == 0 && write_file(path, png.p, png.n, 0600));
    buf_free(&png);
    contact_editor_open(id, NULL, NULL);
    run(.3);
    Rect r;
    CHECK(ui_access_find(app.ui, "Choose a photo", "button", &r));
    snprintf(uri, sizeof uri, "file://%s\r\n", path);
    headless_event(app.win, &(Event){.type = EV_DROP, .x = r.x + 40, .y = r.y + 40, .mime = "text/uri-list", .data = uri, .size = strlen(uri)});
    headless_event(app.win, &(Event){.type = EV_KEY, .key = KEY_ENTER, .mods = MOD_CTRL, .down = true});
    SOON(shows("Use this photo"));
    put_in_book("form-1", "Form Person, renamed there", false);
    run(.1);
    CHECK(press("Use this photo", "button"));
    SOON(contact_get(id)->photo && !contact_form_open());
    CHECK(str_eq(contact_get(id)->name, "Form Person, renamed there"));
    unlink(path);
    contact_form_shut();
    app.view = VIEW_MAIL;
    run(.1);
}
static bool template_named(const char *name) {
    for (int i = 0; i < template_count(); i++) if (str_eq(template_at(i)->name, name)) return true;
    return false;
}

void demo_blob_put(const char *id, const void *p, size_t n);
// 351: "is it encrypted?" has a third answer, and that never sends anything
static void nested(int id, const char *blob, const char *raw) {
    Email *e = email_get(id);
    demo_blob_put(blob, raw, strlen(raw));
    e->files.n = 0;
    vec_push(&e->files, ((Attachment){.part = "2", .blob = (char *)blob, .name = (char *)"old letter.eml", .type = (char *)"message/rfc822", .size = strlen(raw)}));
}
static bool note_says(const Composer *c, const char *what) { const char *s = compose_secret_note(c); if (s && strstr(s, what)) return true; printf("    the note says: %s\n", s ? s : "nothing"); return false; }
static bool offers(int id) {
    told.actions[0] = 0;
    note_waits = 4; // no longer
    vec_push(&fresh, id), notes_show(NULL);
    return strstr(told.actions, "reply");
}
// An earlier letter that is answered with it, and was never loaded: its PGP text may begin after the words that are known (351)
static void test_earlier(int id, const char *from) {
    Email *e = email_get(id), *o = NULL;
    const int was = outbox_count();
    for (int i = 1; i < 500 && !o; i++) { Email *x = email_get(i); if (x && x != e && x->thread != e->thread && !(x->flags & F_DRAFT) && x->message_id && x->body == BODY_READY && about_secret(x) == ABOUT_NOTHING) o = x; }
    CHECK(o);
    if (!o) return;
    e->files.n = 0;
    char *before = e->references, *text = o->text;
    const int thread = e->thread;
    e->references = o->message_id, e->thread = o->thread;
    CHECK(about_secret(e) == ABOUT_NOTHING);
    for (int k = 0; k < 3; k++) { // ordinary, with PGP in its text, never here
        const int n = outbox_count();
        o->body = BODY_LOADING;
        CHECK(about_secret(e) == ABOUT_UNKNOWN && offers(id)); // nothing speaks against it so far
        note_clicked("reply", NULL, "Fawn teapot", (void *)(intptr_t)id);
        run(.3);
        CHECK(note_answers.n == 1 && outbox_count() == n && !app.composers.n);
        if (k == 1) o->text = (char *)"Hello,\n-----BEGIN PGP MESSAGE-----\n\nabc\n-----END PGP MESSAGE-----\n";
        if (k < 2) o->body = BODY_READY; // the third time the line says nothing for as long as anybody waits
        SOON(!note_answers.n);
        CHECK(outbox_count() == n + !k && (!k || open_with("Fawn teapot", from)));
        if (k == 1) CHECK(app.composers.v[0]->about == ABOUT_REPLY);
        o->text = text;
        put_away();
    }
    CHECK(outbox_count() == was + 1);
    // It is known already that it came encrypted, and only the words of this one are on their way: no Reply, and nothing to wait for
    const u32 flags = o->flags;
    const int body = e->body;
    o->body = BODY_READY, o->flags |= F_ENCRYPTED, e->body = BODY_LOADING;
    CHECK(about_secret(e) == ABOUT_UNKNOWN && !offers(id));
    told.actions[0] = 0, note_waits = 0;
    vec_push(&fresh, id), notes_show(NULL);
    CHECK(told.actions[0] && !strstr(told.actions, "reply") && !fresh.n);
    o->flags = flags; CHECK(about_secret(e) == ABOUT_UNKNOWN && offers(id));
    e->body = body, o->body = BODY_READY, e->references = before, e->thread = thread;
}
// The notification names him who wrote. An answer that goes to a list, or to anybody else, is not typed there: one could not see it (651)
static void test_to_others(int id) {
    Email *e = email_get(id);
    const Addrs was = e->reply_to;
    const int n = outbox_count();
    e->reply_to = (Addrs){0};
    CHECK(offers(id));
    for (int k = 0; k < 2; k++) {
        e->reply_to = (Addrs){0};
        addrs_parse(k ? e->from.v[0].email : "Hill walkers <hill@list.example>", &e->reply_to); if (k) addrs_parse("hill@list.example", &e->reply_to);
        CHECK(!offers(id) && strstr(told.actions, "answer"));
        note_clicked("reply", NULL, "Ivory teapot", (void *)(intptr_t)id); // from an older one that still stands there
        SOON(!note_answers.n);
        CHECK(outbox_count() == n && open_with("Ivory teapot", k ? e->from.v[0].email : "hill@list.example"));
        put_away();
        addrs_free(&e->reply_to);
    }
    e->reply_to = was;
}
// A long letter answered from its notification: nobody opens that answer, so it has the quotation whole, and as text too (458)
static void test_long_answer(int id) {
    Email *e = email_get(id);
    char *html = e->html, *text = e->text;
    e->files.n = 0;
    Buf h = {0};
    buf_str(&h, "<p>FIRSTWORD</p><script>bad()</script>");
    for (int i = 0; i < 3000; i++) buf_fmt(&h, "<p>line %d of a long letter</p>", i);
    buf_str(&h, "<p>LASTWORD</p>");
    e->html = h.p, e->text = NULL, e->body = BODY_READY;
    const int was = outbox_count();
    const double undo = cfg.undo_send;
    cfg.undo_send = 60;
    note_clicked("reply", NULL, "Hazel teapot", (void *)(intptr_t)id);
    SOON(!note_answers.n && outbox_count() == was + 1);
    Draft d = {0};
    CHECK(mail_unsend(outbox_at(outbox_count() - 1).id, &d));
    CHECK(d.html && d.text && strstr(d.html, "Hazel teapot") && strstr(d.html, "FIRSTWORD") && strstr(d.html, "line 2999 of") && strstr(d.html, "LASTWORD") && !strstr(d.html, "<script"));
    CHECK(d.text && strstr(d.text, "Hazel teapot") && strstr(d.text, "> line 2999 of") && strstr(d.text, "> LASTWORD") && !strstr(d.text, "bad()"));
    draft_free(&d);
    cfg.undo_send = undo;
    e->html = html, e->text = text;
    free(h.p);
}
// The first mail is still coming, and the letter that this one answers is not here yet. Whoever has a key is not taken at his word unseen: the answer waits for it, and when it does not
// come it lies open, with the note. When it comes, and was not encrypted, the answer goes
static void test_first_mail(int id, const char *from) {
    Email *e = email_get(id), *o = NULL;
    Account *a = account_get(e->account);
    char err[CRYPT_ERR], *before = e->references;
    const float all = a->sync;
    for (int i = 1; i < 500 && !o; i++) { Email *x = email_get(i); if (x && x != e && !(x->flags & F_DRAFT) && x->message_id && x->body == BODY_READY && about_secret(x) == ABOUT_NOTHING) o = x; }
    CHECK(o && pgp_generate("Me", a->identities.v[0].email, "open sesame", err));
    if (!o) return;
    for (int comes = 0; comes < 2; comes++) {
        const int n = outbox_count();
        a->sync = .5f, e->body = BODY_READY, e->files.n = 0;
        e->references = (char *)"never-seen@x.example";
        CHECK(about_secret(e) == ABOUT_MISSING);
        note_clicked("reply", NULL, "Green teapot", (void *)(intptr_t)id);
        run(1);
        CHECK(note_answers.n == 1 && outbox_count() == n && !app.composers.n);
        if (comes) e->references = o->message_id; // it is here
        for (int i = 0; i < 120 && note_answers.n; i++) run(.1);
        CHECK(!note_answers.n && outbox_count() == n + comes);
        if (!comes) CHECK(open_with("Green teapot", from) && !app.composers.v[0]->d.encrypt && compose_secret_note(app.composers.v[0]) && strstr(compose_secret_note(app.composers.v[0]), "is not in your mailbox"));
        put_away();
    }
    e->references = before, a->sync = all;
}
static void test_not_known(int id, const char *from) {
    Email *e = email_get(id);
    void *user = (void *)(intptr_t)id;
    const int waiting = outbox_count();
    const u32 flags = e->flags;
    typeof(e->files) files = e->files;
    e->files = (typeof(files)){0};
    // Files are said to be there, and are not known yet: no Reply. What is typed all the same waits for them
    e->body = BODY_LOADING, e->flags |= F_ATTACH;
    CHECK(about_secret(e) == ABOUT_UNKNOWN && !offers(id));
    e->flags &= ~(u32)F_ATTACH;
    CHECK(about_secret(e) == ABOUT_UNKNOWN && offers(id));
    note_clicked("reply", NULL, "Amber teapot", user);
    vec_push(&e->files, ((Attachment){.part = "7", .name = (char *)"plan.pdf.asc", .blob = (char *)"plan-asc", .type = (char *)"application/octet-stream", .size = 9}));
    demo_blob_put("plan-asc", "encrypted", 9); // what a file is called says what it is only when it has been looked into
    here(id);
    SOON(open_with("Amber teapot", from));
    CHECK(outbox_count() == waiting && open_with("Amber teapot", from) && app.composers.v[0]->about == ABOUT_FILE);
    put_away();
    e->files.n = 0;
    // Files are announced: the notification waits a moment for their names, and then Reply is there for an ordinary one
    for (int k = 0; k < 3; k++) { // ordinary, encrypted, never known
        e->body = BODY_LOADING, e->flags |= F_ATTACH, told.actions[0] = 0, note_waits = 0;
        vec_push(&fresh, id), notes_show(NULL);
        run(.2);
        CHECK(!told.actions[0]);
        if (k < 2) {
            vec_push(&e->files, ((Attachment){.part = "7", .name = (char *)(k ? "menu.pdf.gpg" : "menu.pdf"), .type = (char *)"application/pdf", .size = 9}));
            here(id), run(.6);
        } else run(2.5);
        CHECK((told.actions[0] && !!strstr(told.actions, "reply") == !k && !fresh.n) || (printf("    way %d: %s\n", k, told.actions), false));
        e->files.n = 0, e->flags &= ~(u32)F_ATTACH;
    }
    // The line broke: it never comes
    for (int late = 0; late < 2; late++) {
        e->body = BODY_LOADING;
        note_clicked("reply", NULL, "Bronze teapot", user);
        run(.1);
        CHECK(outbox_count() == waiting && !app.composers.n);
        if (late) run(6.3); else e->body = BODY_FAILED, email_told(id, false);
        CHECK(outbox_count() == waiting && open_with("Bronze teapot", from));
        put_away();
    }
    // Locked: the same, and it is said, for nothing of it can be seen
    app.locked = true, told.title[0] = 0;
    e->body = BODY_LOADING;
    note_clicked("reply", NULL, "Copper teapot", user);
    e->body = BODY_FAILED, email_told(id, false);
    CHECK(outbox_count() == waiting && open_with("Copper teapot", from) && str_eq(told.title, "Your answer was not sent yet") && !strstr(told.body, "teapot"));
    app.locked = false;
    put_away();
    // A letter attached whole that nobody has looked at
    e->body = BODY_READY;
    static const char open_[] = "From: a@x.example\r\nSubject: Tea\r\nContent-Type: text/plain\r\n\r\nAt four\r\n", shut[] =
        "From: a@x.example\r\nSubject: Tea\r\nMIME-Version: 1.0\r\nContent-Type: multipart/encrypted; protocol=\"application/pgp-encrypted\"; boundary=b\r\n\r\n--b\r\nContent-Type: application/pgp-encrypted\r\n\r\n"
        "Version: 1\r\n--b\r\nContent-Type: application/octet-stream\r\n\r\n-----BEGIN PGP MESSAGE-----\r\n\r\nabc\r\n-----END PGP MESSAGE-----\r\n--b--\r\n";
    for (int k = 0; k < 2; k++) {
        const int n = outbox_count();
        nested(id, k ? "nest-shut" : "nest-open", k ? shut : open_);
        CHECK(about_secret(e) == ABOUT_UNKNOWN && !offers(id));
        note_clicked("reply", NULL, "Denim teapot", user);
        CHECK(outbox_count() == n && !app.composers.n && note_answers.n == 1); // it is read first
        SOON(!note_answers.n);
        CHECK(about_secret(e) == (k ? ABOUT_WITHIN : ABOUT_NOTHING) && outbox_count() == n + !k);
        if (k) CHECK(open_with("Denim teapot", from) && app.composers.v[0]->d.encrypt && note_says(app.composers.v[0], "The original letter came with an encrypted file.")); // on, whoever has a key: only the person turns it off
        CHECK(offers(id) == !k);
        put_away();
    }
    // In whatever it came and however it is named: an encrypted file in a letter that is attached, as .eml and as what Outlook writes, and one that is too large to be looked into
    static const char *const FILES[] = {"private.gpg", "private.pdf.asc", "private.p7m", "private.pdf", "signature.asc", "plan.pdf.asc"};
    for (int k = 0; k < COUNT(FILES) * 2; k++) {
        const char *name = FILES[k / 2];
        Buf raw = {0};
        if (k & 1) { // the smallest winmail.dat with one file
            #define ATTRIBUTE(level, id, p, n, raw) do { const u32 id_ = id, n_ = (u32)(n); u32 sum = 0; buf_ch(&raw, level); buf_add(&raw, &id_, 4); buf_add(&raw, &n_, 4); buf_add(&raw, p, n_); for (u32 i_ = 0; i_ < n_; i_++) sum += ((const u8 *)(p))[i_]; buf_add(&raw, &sum, 2); } while (0)
            buf_add(&raw, "\x78\x9f\x3e\x22\1\0", 6);
            ATTRIBUTE(1, 0x0002800C, "Words", 6, raw);
            for (int f = 0; f < 2; f++) { // the second is plan.pdf
                const char *is = f ? "plan.pdf" : name;
                ATTRIBUTE(2, 0x00069002, "\1\0\0\0\0\0\0\0\0\0\0\0\0\0", 14, raw);
                ATTRIBUTE(2, 0x00018010, is, strlen(is) + 1, raw);
                ATTRIBUTE(2, 0x0006800F, "\1\2\3\4", 4, raw);
            }
        } else buf_fmt(&raw, "From: a@x.example\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n--b\r\n\r\nx\r\n--b\r\nContent-Type: application/octet-stream; name=\"%s\"\r\n\r\n1234\r\n--b\r\nContent-Type: application/pdf; name=\"plan.pdf\"\r\n\r\n1234\r\n--b--\r\n", name);
        char blob[20];
        snprintf(blob, sizeof blob, "named-%d", k);
        demo_blob_put(blob, raw.p, raw.n);
        e->files.n = 0;
        vec_push(&e->files, ((Attachment){.part = "2", .blob = blob, .name = (char *)(k & 1 ? "winmail.dat" : "old letter.eml"), .type = (char *)(k & 1 ? "application/ms-tnef" : "message/rfc822"), .size = raw.n}));
        about_learn(e);
        SOON(!about_looking(e));
        const About is = about_secret(e);
        CHECK(is == (k / 2 < 3 ? ABOUT_WITHIN : ABOUT_NOTHING) || (printf("    %s in %s: %d\n", name, k & 1 ? "winmail.dat" : "an .eml", is), false));
        buf_free(&raw);
    }
    // Every file counts, and the one that asks for most care decides, wherever it stands; and a winmail.dat is one under any name or kind, for the reader and for this
    static const char *const AS[][2] = {{"details.dat", "application/vnd.ms-tnef"}, {"details.dat", "application/octet-stream"}, {"winmail.dat", "application/octet-stream"}, {"ATT00001", ""}, {"details.bin", "application/octet-stream"}, {"details.xyz", "application/octet-stream"}, {"details", "application/x-unknown"}, {"details.v2", "foo/bar"}, {"a plan", "application/"}};
    Buf tnef = {0};
    buf_add(&tnef, "\x78\x9f\x3e\x22\1\0", 6);
    ATTRIBUTE(2, 0x00069002, "\1\0\0\0\0\0\0\0\0\0\0\0\0\0", 14, tnef);
    ATTRIBUTE(2, 0x00018010, "private.gpg", 12, tnef);
    ATTRIBUTE(2, 0x0006800F, "\1\2\3\4", 4, tnef);
    for (int k = 0; k < COUNT(AS) * 3; k++) {
        char blob[20];
        snprintf(blob, sizeof blob, "kinds-%d", k);
        demo_blob_put(blob, tnef.p, tnef.n);
        e->files.n = 0;
        if (k % 3 == 1) vec_push(&e->files, ((Attachment){.part = "3", .blob = (char *)"plan", .name = (char *)"plan.pdf.gpg", .type = (char *)"application/octet-stream", .size = 4}));
        vec_push(&e->files, ((Attachment){.part = "2", .blob = blob, .name = (char *)AS[k / 3][0], .type = (char *)AS[k / 3][1], .size = tnef.n}));
        if (k % 3 == 2) vec_push(&e->files, ((Attachment){.part = "3", .blob = (char *)"plan", .name = (char *)"plan.pdf.gpg", .type = (char *)"application/octet-stream", .size = 4}));
        CHECK(about_secret(e) == ABOUT_UNKNOWN);
        about_learn(e);
        SOON(!about_looking(e));
        CHECK(about_secret(e) == ABOUT_WITHIN || (printf("    %s, %s, %d: %d\n", AS[k / 3][0], AS[k / 3][1], k % 3, about_secret(e)), false));
        note_clicked("reply", NULL, "Garnet teapot", user);
        SOON(open_with("Garnet teapot", from));
        CHECK(app.composers.n && app.composers.v[0]->d.encrypt);
        put_away();
    }
    buf_free(&tnef);
    // What says that it is something else is taken for that: nothing is fetched, and nothing waits, so that an answer without a connection does not stand there with Encrypt on
    static const struct { const char *name, *type, *cid; } PLAIN[] = {{"plan.pdf", "application/pdf"}, {"holiday.jpg", "image/jpeg"}, {"image001.png", "image/png", "image001@x"}, {"", "image/gif", "two@x"}, {"Scan.PDF", "application/octet-stream"}, {"holiday.HEIC", "application/octet-stream"},
        {"table.xlsx", "application/octet-stream"}, {"all.zip", "application/zip"}, {"song", "audio/mpeg"}, {"film.bin", "video/mp4"}, {"notes.dat", "text/plain"}, {"signature.asc", "application/pgp-signature"}, {"smime.p7s", "application/pkcs7-signature"}, {"smime.p7s", "application/octet-stream"}, {"0x12AB.asc", "application/pgp-keys"}};
    for (int k = 0; k <= COUNT(PLAIN); k++) { // each, and then a letter with all of them
        e->files.n = 0;
        for (int i = 0; i < COUNT(PLAIN); i++) if (i == k || k == COUNT(PLAIN))
            vec_push(&e->files, ((Attachment){.part = "2", .blob = (char *)"never-fetched", .name = (char *)PLAIN[i].name, .type = (char *)PLAIN[i].type, .cid = (char *)PLAIN[i].cid, .size = i & 1 ? 60 << 20 : 4000}));
        const char *what = k < COUNT(PLAIN) ? PLAIN[k].name : "all of them";
        CHECK((about_secret(e) == ABOUT_NOTHING && offers(id)) || (printf("    %s: %d\n", what, about_secret(e)), false));
        about_learn(e);
        CHECK(!about_looking(e) || (printf("    %s is fetched\n", what), false));
        if (k >= 2 && k < COUNT(PLAIN)) continue;
        const int n = outbox_count();
        note_clicked("reply", NULL, "Porcelain teapot", user);
        run(.1);
        CHECK(outbox_count() == n + 1 && !app.composers.n && !about_looking(e)); // it goes at once: nobody has to ask
    }
    // Called encrypted, or of a kind that is: that says something as well, and it is looked into
    static const char *const SEALED[][2] = {{"plan.pdf.gpg", "application/octet-stream"}, {"plan.pgp", "application/pdf"}, {"smime.p7m", "application/octet-stream"}, {"x", "application/pkcs7-mime"}, {"y", "application/pgp-encrypted"}, {"old.eml", "application/pdf"}, {"old.msg", "image/png"}, {"old.pdf", "message/rfc822"}, {"old.pdf", "application/ms-tnef"}};
    for (int k = 0; k < COUNT(SEALED); k++) {
        e->files.n = 0;
        vec_push(&e->files, ((Attachment){.part = "2", .blob = (char *)"never-fetched", .name = (char *)SEALED[k][0], .type = (char *)SEALED[k][1], .size = 4000}));
        const bool said_so = k >= 2 && k <= 4; // its kind alone says that it is encrypted
        CHECK(about_secret(e) == (said_so ? ABOUT_SEALED : ABOUT_UNKNOWN) || (printf("    %s, %s: %d\n", SEALED[k][0], SEALED[k][1], about_secret(e)), false));
    }
    demo_blob_put("holiday", "\xFF\xD8\xFF\xE0 JFIF", 9); // and one whose bytes are here as well
    e->files.n = 0;
    vec_push(&e->files, ((Attachment){.part = "2", .blob = (char *)"holiday", .name = (char *)"holiday.jpg", .type = (char *)"image/jpeg", .size = 9}));
    CHECK(about_secret(e) == ABOUT_NOTHING && offers(id));
    about_learn(e);
    SOON(!about_looking(e));
    CHECK(about_secret(e) == ABOUT_NOTHING);
    demo_blob_put("plain-dat", "1234", 4); // one that only might be: it was looked into, and is nothing
    e->files.n = 0;
    vec_push(&e->files, ((Attachment){.part = "2", .blob = (char *)"plain-dat", .name = (char *)"table.dat", .type = (char *)"application/octet-stream", .size = 4}));
    about_learn(e);
    SOON(!about_looking(e));
    CHECK(about_secret(e) == ABOUT_NOTHING);
    for (int k = 0; k < 3; k++) {
        e->files.n = 0;
        vec_push(&e->files, ((Attachment){.part = "2", .blob = (char *)"never-fetched", .name = (char *)(k ? k == 1 ? "large.msg" : "winmail.dat" : "large.eml"), .type = (char *)"application/octet-stream", .size = 41 << 20}));
        CHECK(about_secret(e) == ABOUT_UNKNOWN && !offers(id));
        note_clicked("reply", NULL, "Fireclay teapot", user);
        SOON(open_with("Fireclay teapot", from));
        CHECK(app.composers.n && app.composers.v[0]->d.encrypt);
        for (double end = now_s() + 1; now_s() < end;) run(.05);
        CHECK(app.composers.n && app.composers.v[0]->d.encrypt); // and it stays on
        put_away();
    }
    Buf many = {0}; // the encrypted part is behind all that are read: nobody has seen it, and nobody says that there is none
    buf_str(&many, "From: a@x.example\r\nSubject: Tea\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=b\r\n\r\n");
    for (int i = 0; i < 4200; i++) buf_str(&many, "--b\r\n\r\nx\r\n");
    buf_str(&many, "--b\r\nContent-Type: application/pgp-encrypted\r\n\r\nVersion: 1\r\n--b--\r\n");
    nested(id, "nest-many", many.p);
    about_learn(e);
    SOON(!about_looking(e));
    CHECK(about_secret(e) == ABOUT_UNKNOWN && !offers(id));
    buf_free(&many);
    test_earlier(id, from);
    test_to_others(id);
    test_long_answer(id);
    // An Outlook letter as a file that cannot be fetched: never answered unseen. It may be encrypted like any other attached letter that nobody has looked into, so Encrypt is on
    vec_push(&e->files, ((Attachment){.part = "9", .name = (char *)"Old letter.msg", .type = (char *)"application/octet-stream", .size = 9}));
    const int now = outbox_count();
    CHECK(about_secret(e) == ABOUT_UNKNOWN && !offers(id));
    note_clicked("reply", NULL, "Ebony teapot", user);
    SOON(open_with("Ebony teapot", from));
    for (double end = now_s() + 2; now_s() < end && !compose_secret_note(app.composers.v[0]);) run(.05); // it says nothing as long as it may still find out
    CHECK(outbox_count() == now && app.composers.v[0]->d.encrypt && note_says(app.composers.v[0], "It is not known whether the original letter was encrypted."));
    put_away();
    vec_free(&e->files);
    e->files = files, e->flags = flags;
    memset(shown_notes, 0, sizeof shown_notes);
}

int main(void) {
    char dir[] = "/tmp/test-notes-XXXXXX";
    if (!mkdtemp(dir)) return 1;
    static const char *const vars[] = {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    app_run.headless = true;
    loop_init();
    settings_load();
    cfg.undo_send = 120; // what is answered here waits, however slow the machine is
    CHECK(plat_init(true));
    font_init();
    app_begin(true, 1, (char *[]){"fosta", NULL});
    run(.3);

    int id = inbox_letter();
    char from[200];
    snprintf(from, sizeof from, "%s", email_get(id)->from.v[0].email);
    void *user = (void *)(intptr_t)id;

    // As usual: it goes, and nothing opens
    int waiting = outbox_count();
    note_clicked("reply", NULL, "One &amp; two", user);
    run(.1);
    CHECK(outbox_count() == waiting + 1 && !app.composers.n);

    // Without an account of its own it cannot be sent
    int account = email_get(id)->account;
    email_get(id)->account = 9999;
    note_clicked("reply", NULL, "Cannot leave", user);
    run(.1);
    CHECK(outbox_count() == waiting + 1);
    CHECK(open_with("Cannot leave", from));
    put_away();

    // The same while Fosta is locked: the letter waits behind the lock
    app.locked = true;
    note_clicked("reply", NULL, "Behind the lock", user);
    CHECK(open_with("Behind the lock", from));
    app.locked = false;
    email_get(id)->account = account;
    put_away();

    // An encrypted letter is not answered in the clear: neither sent at once nor laid among the drafts
    email_get(id)->flags |= F_ENCRYPTED;
    waiting = outbox_count();
    note_clicked("reply", NULL, "A secret", user);
    run(.1);
    CHECK(outbox_count() == waiting);
    CHECK(open_with("A secret", from) && app.composers.v[0]->d.encrypt);
    put_away();
    email_get(id)->flags &= ~(u32)F_ENCRYPTED;
    // Encrypted inside of a signature or of what a list has added; signed in one piece that nobody has opened yet
    for (int k = 0; k < 2; k++) {
        const u32 kind = k ? F_SIGNED | F_OPAQUE : F_INSIDE;
        email_get(id)->flags |= kind;
        note_clicked("reply", NULL, "Not in the clear", user);
        run(.1);
        CHECK(outbox_count() == waiting && open_with("Not in the clear", from) && app.composers.v[0]->d.encrypt);
        put_away();
        static const Cmd ways[] = {CMD_REPLY, CMD_REPLY_ALL, CMD_FORWARD, CMD_FORWARD_FILE};
        for (int i = 0; i < COUNT(ways); i++) {
            app.thread = email_get(id)->thread, app.cursor = app.query.threads ? app.thread : id;
            cmd_run(ways[i]);
            run(.05);
            CHECK(app.composers.n == 1 && app.composers.v[0]->d.encrypt);
            put_away();
        }
        email_get(id)->flags &= ~kind;
    }
    // In the clear, but with an encrypted file: not sent unasked. It opens, and says what it cannot do
    vec_push(&email_get(id)->files, ((Attachment){.part = "7", .name = (char *)"plan.pdf.gpg", .blob = (char *)"plan-gpg", .type = (char *)"application/octet-stream", .size = 9}));
    demo_blob_put("plan-gpg", "encrypted", 9);
    note_clicked("reply", NULL, "About the plan", user);
    SOON(open_with("About the plan", from));
    CHECK(outbox_count() == waiting && open_with("About the plan", from) && !app.composers.v[0]->d.encrypt && compose_secret_note(app.composers.v[0]));
    put_away();
    email_get(id)->files.n--;
    // A signature alone asks for nothing
    email_get(id)->flags |= F_SIGNED;
    CHECK(!email_sealed(email_get(id)));
    email_get(id)->flags &= ~(u32)F_SIGNED;
    char *preview = email_get(id)->preview; // PGP in the text itself: only the beginning of the letter tells
    email_get(id)->preview = (char *)"-----BEGIN PGP MESSAGE----- hQEMA";
    note_clicked("reply", NULL, "Another secret", user);
    run(.1);
    CHECK(outbox_count() == waiting);
    CHECK(open_with("Another secret", from) && app.composers.v[0]->d.encrypt);
    put_away();
    app.thread = email_get(id)->thread, app.cursor = app.query.threads ? app.thread : id; // R in the window
    cmd_run(CMD_REPLY);
    run(.1);
    CHECK(app.composers.n == 1 && app.composers.v[0]->d.encrypt);
    put_away();
    email_get(id)->preview = preview;

    // The words of a letter are not here yet: whatever takes them along waits for them (282, 283)
    Email *slow = email_get(id);
    app.thread = 0, app.cursor = app.query.threads ? slow->thread : id;
    slow->body = BODY_LOADING;
    cmd_run(CMD_FORWARD);
    run(.1);
    CHECK(!app.composers.n);
    here(id);
    CHECK(app.composers.n == 1 && app.composers.v[0]->d.forward_email == id);
    put_away();
    // Somebody who has gone on meanwhile is left in peace
    slow->body = BODY_LOADING;
    cmd_run(CMD_REPLY);
    run(.1);
    cmd_run(CMD_GO_CALENDAR);
    here(id);
    CHECK(!app.composers.n);
    cmd_run(CMD_GO_MAIL);
    // It does not come at all: an answer goes on with what there is, a forward does not
    slow->body = BODY_LOADING;
    app.thread = 0, app.cursor = app.query.threads ? slow->thread : id;
    cmd_run(CMD_FORWARD);
    run(6.3);
    CHECK(!app.composers.n && ui_access_find(app.ui, "This letter could not be loaded", "alert", &(Rect){0}));
    shell_error(NULL);
    // An answer from a notification waits as well. When the program ends before, nobody knows what it answers: kept, not sent
    waiting = outbox_count();
    slow->body = BODY_LOADING;
    note_clicked("reply", NULL, "Before the end", user);
    run(.1);
    CHECK(outbox_count() == waiting && note_answers.n == 1);
    told.title[0] = 0;
    answers_flush();
    CHECK(outbox_count() == waiting && !note_answers.n && open_with("Before the end", from) && app.composers.v[0]->touched && str_eq(told.title, "Your answer was not sent yet"));
    here(id);
    CHECK(outbox_count() == waiting && app.composers.n == 1);
    put_away();
    test_not_known(id, from);
    test_first_mail(id, from);
    waiting = outbox_count();

    // The letter was deleted for good in the meantime
    shown_notes[0].email = id, shown_notes[0].note = 0;
    snprintf(shown_notes[0].who, sizeof shown_notes[0].who, "%s", from);
    snprintf(shown_notes[0].subject, sizeof shown_notes[0].subject, "Tea");
    act_trash(&id, 1);
    act_trash(&id, 1);
    CHECK(!email_get(id));
    note_clicked("reply", NULL, "Too late <", user);
    run(.1);
    CHECK(open_with("Too late &lt;", from));
    CHECK(app.composers.n && str_eq(app.composers.v[0]->d.subject, "Re: Tea"));
    CHECK(app.composers.v[0]->d.encrypt && compose_secret_note(app.composers.v[0]) && strstr(compose_secret_note(app.composers.v[0]), "It is not known whether")); // gone is not known either
    put_away();

    // A notification: with the stamp of whom it is from, unless that is a lie; no Reply where it would go out in the clear
    Email *e = email_get(inbox_letter());
    e->flags &= ~(u32)(F_SEEN | F_ENCRYPTED);
    CHECK(cfg.notify_shows == 1); // as it comes: sender and subject, and no word of the letter
    cfg.notify = true;
    vec_push(&fresh, e->id), notes_show(NULL);
    CHECK(str_eq(told.title, person_name(e->from.v[0].email, e->from.v[0].name)));
    CHECK(told.icon != brand_image(BRAND_APP, 128) && strstr(told.actions, "reply"));
    char *own = e->from.v[0].name, *text = e->preview;
    e->preview = (char *)"Words of the letter";
    vec_push(&fresh, e->id), notes_show(NULL);
    CHECK(str_eq(told.body, e->subject));
    cfg.notify_shows = 2;
    vec_push(&fresh, e->id), notes_show(NULL);
    CHECK(str_starts(told.body, e->subject) && str_ends(told.body, "\nWords of the letter"));
    e->flags |= F_ENCRYPTED; // sealed: its words never, whatever was chosen
    vec_push(&fresh, e->id), notes_show(NULL);
    CHECK(str_eq(told.body, e->subject));
    e->flags &= ~(u32)F_ENCRYPTED;
    cfg.notify_shows = 0;
    vec_push(&fresh, e->id), notes_show(NULL);
    CHECK(str_eq(told.title, "New mail") && !told.body[0] && told.icon == brand_image(BRAND_APP, 128));
    cfg.notify_shows = 2, app.locked = true; // locked: as if nothing were to be shown
    vec_push(&fresh, e->id), notes_show(NULL);
    CHECK(str_eq(told.title, "New mail") && !told.body[0]);
    app.locked = false, cfg.notify_shows = 1;
    e->preview = text;
    int dmarc = e->dmarc;
    e->from.v[0].name = (char *)"The Bank", e->dmarc = 2;
    e->flags |= F_ENCRYPTED;
    vec_push(&fresh, e->id), notes_show(NULL);
    CHECK(str_eq(told.title, "The Bank"));
    CHECK(told.icon == brand_image(BRAND_APP, 128) && !strstr(told.actions, "reply"));
    e->from.v[0].name = NULL;
    char *address = e->from.v[0].email;
    e->from.v[0].email = (char *)"nino.beridze.post.example.accounts.security.department@really-from-here.example";
    vec_push(&fresh, e->id), notes_show(NULL);
    CHECK(strlen(told.title) <= 62 && str_ends(told.title, "@really-from-here.example"));
    e->from.v[0].email = address;
    e->from.v[0].name = own, e->dmarc = dmarc;
    e->flags &= ~(u32)F_ENCRYPTED;

    // Locked: what the desktop still shows of letters, one or several, goes; that a letter has not gone is said without its name (670)
    {
        extern int lock_rounds;
        lock_rounds = 1;
        set_lock("tea");
        vec_push(&fresh, e->id), notes_show(NULL);
        for (int i = 0; i < 4; i++) vec_push(&fresh, e->id);
        notes_show(NULL);
        CHECK(strstr(told.title, "4 new letters") && *told.body);
        int still = 0;
        for (int i = 0; i < COUNT(shown_notes); i++) still += shown_notes[i].note != 0;
        CHECK(still >= 2);
        closes = 0;
        app_lock();
        run(.2);
        CHECK(app.locked && closes == still);
        for (int i = 0; i < COUNT(shown_notes); i++) CHECK(!shown_notes[i].note);
        set_lock(NULL);
        app.locked = false;
        run(.1);
    }

    // a sent letter comes back when nobody has answered, and stays away when somebody has. In the demo Nino answers
    for (int i = outbox_count(); i-- > 0;) mail_unsend(outbox_at(i).id, NULL); // she answers once, and not to what was written to her above
    CHECK(!outbox_count());
    cfg.undo_send = 10;
    send_reminding("nino.beridze@post.example", "Anybody there?");
    send_reminding("tomasz@far.example", "Hello?");
    COMES(letter_named("Re: Anybody there?", false));
    int answered_one = letter_named("Anybody there?", true), silent = letter_named("Hello?", true);
    CHECK(letter_named("Re: Anybody there?", false) && answered_one && silent);
    CHECK(!in_inbox(answered_one) && !in_inbox(silent));
    clock_shift = 2 * 86400;
    times_check();
    CHECK(in_inbox(silent));
    CHECK(!in_inbox(answered_one));
    clock_shift = 0;

    // In somebody else's mailbox a notification offers only what may be done (397)
    {
        Account *acc = account_get(e->account);
        Mailbox *in = box_get(e->boxes.v[0]);
        const int parent = acc->parent;
        acc->parent = 999, in->may_remove = in->may_seen = false;
        vec_push(&fresh, e->id), notes_show(NULL);
        CHECK(!strstr(told.actions, "archive") && !strstr(told.actions, "read") && strstr(told.actions, "reply"));
        told.title[0] = 0;
        note_clicked("archive", NULL, NULL, (void *)(intptr_t)e->id); // it was offered before the owner changed his mind
        CHECK(told.title[0] && in_inbox(e->id));
        in->may_remove = in->may_seen = true, acc->parent = parent;
    }
    // At night it offers quiet hours in the place of "Mark as read", as long as there are none
    const time_t now = time(NULL);
    for (int hour = 0; hour < 24; hour++) {
        struct tm utc;
        gmtime_r(&now, &utc);
        char zone[16];
        snprintf(zone, sizeof zone, "XXX%d", (utc.tm_hour - hour + 36) % 24 - 12); // here it is that hour now
        setenv("TZ", zone, 1), tzset();
        const bool night = hour >= 22 || hour < 7;
        cfg.quiet_from = cfg.quiet_to = -1;
        vec_push(&fresh, e->id), notes_show(NULL);
        CHECK(!!strstr(told.actions, "night") == night && !!strstr(told.actions, "read") == !night && strstr(told.actions, "archive"));
        for (int i = 0; i < 4; i++) vec_push(&fresh, e->id);
        notes_show(NULL);
        CHECK(!!strstr(told.actions, "night") == night);
        if (!night) { unsetenv("TZ"), tzset(); continue; }
        if (hour % 2) note_clicked("night", NULL, NULL, (void *)(intptr_t)e->id); else several_clicked("night", NULL, NULL, NULL);
        CHECK(cfg.quiet_from == 22 * 60 && cfg.quiet_to == 7 * 60 && quiet_now() && !(e->flags & F_SEEN));
        vec_push(&fresh, e->id), notes_show(NULL);
        CHECK(!strstr(told.actions, "night") && strstr(told.actions, "read"));
        // Pressed with the window out of sight it is answered where it was pressed, with a way back and one to the hours (398)
        cfg.quiet_from = cfg.quiet_to = -1;
        win_emit(app.win, &(Event){.type = EV_FOCUS});
        night_quiet();
        CHECK(str_starts(told.title, "Quiet from ") && strstr(told.actions, "Undo") && strstr(told.actions, "Change"));
        night_changed("undo", NULL, NULL, NULL);
        CHECK(cfg.quiet_from < 0);
        win_emit(app.win, &(Event){.type = EV_FOCUS, .focused = true});
        night_quiet();
        unsetenv("TZ"), tzset(); // the calendar keeps the zones it has seen
        run(.1);
        CHECK(ui_access_find(app.ui, "Quiet from ", "alert", &(Rect){0}));
        night_back(NULL);
        CHECK(cfg.quiet_from < 0 && !quiet_now());
    }

    // The last letter of the open conversation is deleted on another device: nothing is open any more (241)
    int gone = inbox_letter();
    Thread *t = thread_get(email_get(gone)->thread);
    Vec(int) all = {0};
    for (int i = 0; i < t->emails.n; i++) vec_push(&all, t->emails.v[i]);
    open_thread(t->id);
    run(.1);
    CHECK(app.thread == t->id);
    act_trash(all.v, all.n), act_trash(all.v, all.n);
    vec_free(&all);
    views_repaint();
    run(.2);
    CHECK(!app.thread);
    // With one account left its inbox is the place, not All inboxes (253)
    go_box(SMART_ALL_INBOXES);
    CHECK(app.query.box == SMART_ALL_INBOXES);
    while (account_count() > 1) account_remove(account_at(account_count() - 1)->id);
    run(.3);
    CHECK(app.query.box == box_role(account_first()->id, ROLE_INBOX)->id);

    // Files dropped onto a mailbox: letters go into it, and what cannot be read is said (265)
    int archive = box_role(account_first()->id, ROLE_ARCHIVE)->id, before = box_get(archive)->total;
    char path[80], uris[400];
    snprintf(path, sizeof path, "%s/old one.eml", dir);
    static const char eml[] = "From: Lia <lia@far.example>\r\nSubject: From the old program\r\nDate: Fri, 25 Dec 2020 10:00:00 +0000\r\nMessage-ID: <o1@far.example>\r\n\r\nHello\r\n";
    CHECK(write_file(path, eml, sizeof eml - 1, 0600));
    snprintf(uris, sizeof uris, "file://%s/old%%20one.eml\r\nfile://%s/none.xyz\r\n", dir, dir);
    files_dropped(uris, strlen(uris), archive);
    run(.3);
    CHECK(box_get(archive)->total == before + 1);
    CHECK(ui_access_find(app.ui, "“none.xyz”: This file cannot be read here.", "alert", &(Rect){0}));
    CHECK(ui_access_find(app.ui, "Imported 1 letter into Archive", "alert", &(Rect){0}));

    // A letter that was called sent and has not gone: said by the bar, and by the desktop when the window is not in front (312, 313)
    Draft d = {.account = account_first()->id, .subject = xstrdup("Three keys"), .html = xstrdup("<p>Here</p>")};
    addrs_parse("nobody@far.example", &d.to);
    go_box(SMART_ALL_INBOXES);
    shell_error(NULL);
    told.title[0] = 0;
    int out = mail_send(&d, 0);
    model_sent(out, SENT_NO, "Mailbox does not exist.");
    run(.2);
    CHECK(ui_access_find(app.ui, "Your letter “Three keys” could not be sent.", "alert", &(Rect){0}));
    CHECK(!told.title[0]); // the window is in front, the bar is enough
    stuck_show();
    COMES(app.thread);
    live(.2); // it is shown, and so he has seen it
    CHECK(app.thread && str_eq(email_get(thread_get(app.thread)->emails.v[0])->subject, "Three keys"));
    go_box(SMART_ALL_INBOXES);
    run(.2);
    CHECK(!ui_access_find(app.ui, "Your letter “Three keys” could not be sent.", "alert", &(Rect){0})); // he has seen it
    outbox_retry(out); // and it is refused again
    for (int i = 0; i < outbox_count(); i++) if (outbox_at(i).id == out) CHECK(outbox_at(i).state != 2);
    headless_event(app.win, &(Event){.type = EV_FOCUS});
    free(d.subject), d.subject = xstrdup("Perhaps");
    out = mail_send(&d, 0);
    model_sent(out, SENT_DOUBT, "Nobody can tell.");
    run(.2);
    CHECK(str_eq(told.title, "A letter may not have arrived"));
    CHECK(ui_access_find(app.ui, "Your letter “Perhaps” may not have arrived.", "alert", &(Rect){0}));
    CHECK(mail_unsend(out, NULL));
    run(.2);
    CHECK(!ui_access_find(app.ui, "Your letter “Perhaps” may not have arrived.", "alert", &(Rect){0}));
    draft_free(&d);

    // What the server refuses for good is said in the bar, but not to an empty chair (347)
    Account *acc = account_first();
    shell_error(NULL);
    account_say(acc, "The server did not take the star.");
    run(.2);
    CHECK(acc->news && !ui_access_find(app.ui, "The server did not take the star.", "alert", &(Rect){0})); // the window is not in front since then
    win_emit(app.win, &(Event){.type = EV_FOCUS, .focused = true}); // past the headless desktop, which believes it never went
    run(.2);
    CHECK(!acc->news && ui_access_find(app.ui, "The server did not take the star.", "alert", &(Rect){0}));
    account_say(acc, "The server did not take the date.");
    run(.2);
    CHECK(acc->news && ui_access_find(app.ui, "The server did not take the star.", "alert", &(Rect){0})); // one after the other
    shell_error(NULL);
    run(.2);
    CHECK(!acc->news && ui_access_find(app.ui, "The server did not take the date.", "alert", &(Rect){0}));
    // The same again while it stands there is said already. What is newer comes first, and what it cut short comes back (681)
    account_say(acc, "The server did not take the date.");
    run(.2);
    CHECK(!acc->news);
    account_say(acc, "The server did not take the name.");
    shell_error("This file could not be read.");
    run(.2);
    CHECK(ui_access_find(app.ui, "This file could not be read.", "alert", &(Rect){0}) && acc->news);
    CHECK(press("Close", "button"));
    run(.2);
    CHECK(ui_access_find(app.ui, "The server did not take the date.", "alert", &(Rect){0}) && acc->news);
    CHECK(press("Close", "button")); // closed by the person: that one has been read
    run(.2);
    CHECK(ui_access_find(app.ui, "The server did not take the name.", "alert", &(Rect){0}) && !acc->news);
    shell_error(NULL);
    run(.2);
    CHECK(!ui_access_find(app.ui, "The server did not take", "alert", &(Rect){0}));

    // What is typed in the settings, .8 s before it is written: another page, or the lock comes in between (371)
    const char *const typed[] = {"on another page", "before the lock"};
    CHECK(set_lock("correct horse")); // without one the lock opens by itself
    for (int i = 0; i < 2; i++) {
        bool there = false; // at once, not when its time has come, after .8 s. On a busy machine a frame may be longer in coming than that: then once more, for who waits for the time is late in all of them
        for (int tried = 0; tried < 5 && !there; tried++) {
            char name[60];
            snprintf(name, sizeof name, "%s, %d", typed[i], tried);
            settings_open(PAGE_TEMPLATES);
            run(.2);
            CHECK(press("Add a template", NULL) && press("Name", "text"));
            type(name);
            SOON(stands_in("Name", name)); // the page is left by a call, which waits for no key that is still on its way
            if (template_named(name)) continue; // its time had come before the last letter was typed
            if (i) app_lock(); else settings_open(PAGE_LOOK);
            const double end = now_s() + .5;
            while (now_s() < end && !(there = template_named(name))) loop_step(.005);
            app.locked = false;
            run(.1);
            if (!there) SOON(template_named(name)); // late, but not lost
        }
        CHECK(there);
    }
    // A rule without its end is not thrown away by the lock: it is there when one comes back
    settings_open(PAGE_RULES);
    CHECK(press("Add a rule", NULL) && press("Name of the rule", NULL));
    type("half a rule");
    app_lock();
    SOON(!shows("Name of the rule") && prefs_unfinished());
    app.locked = false;
    views_repaint();
    SOON(shows("Name of the rule") && prefs_unfinished());
    card_form();
    // Two forms at once: one question, that names neither; then one alone, by its name, but not while Fosta is locked
    const char *const ask_title = "Leave without saving?", *const lost = "What you have not saved will be lost.";
    contact_editor_open(0, NULL, NULL);
    run(.2);
    type("half a contact");
    CHECK(contact_editor_unsaved());
    app_quit();
    SOON(!app_run.quitting && dialog_says(ask_title, lost));
    CHECK(press("Keep editing", "button"));
    SOON(!dialog_says(ask_title, lost) && contact_editor_unsaved() && prefs_unfinished());
    prefs_leave(), app.settings_open = false;
    run(.2);
    app_quit();
    SOON(!app_run.quitting && dialog_says(ask_title, "What you changed in this contact will be lost."));
    app.locked = true;
    views_repaint();
    SOON(dialog_says(ask_title, lost) && !shows("half a contact") && !shows("Add contact"));
    CHECK(press("Cancel", "button"));
    app.locked = false;
    set_lock(NULL);
    views_repaint();
    SOON(shows("Add contact") && contact_editor_unsaved());

    // A letter in a window of its own; the main one in the tray: nothing falls over
    open_message_window(app.query.threads ? mail_list(&app.query).v[0] : email_get(inbox_letter())->thread, 0);
    run(.2);
    views_repaint();
    run(.1);
    CHECK(windows_open());
    app_end();
    char cmd[80];
    snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
    if (system(cmd)) bad++;
    puts(bad ? "FAILED" : "ok");
    return bad != 0;
}
