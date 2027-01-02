// The composer: letters being written, on sheets of paper that stand docked in
// the main window, lie enlarged over it, or have a window of their own.
#include "app/compose.h"
#include "app/reader_look.h"
#include "app/shell.h"
#include "base/loop.h"
#include "mail/draft_json.h"
#include "pim/pim.h"
#include "sys/sys.h"
#include <math.h>

enum { STRIP = 40, FOOT = 56, FORMAT = 36, DOCK_W = 568, DOCK_H = 660, TAB_W = 236, LARGE_W = 800, MARGIN = 16 };
static int count;          // numbers given out
static Composer *front;    // the one the keyboard means


// ── Finding, opening, leaving ───────────────────────────────────
Composer *compose_by_num(int num) {
    for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i]->num == num && !app.composers.v[i]->dead) return app.composers.v[i];
    return NULL;
}
Id comp_id(Composer *c, const char *name) { return hash_bytes(name, strlen(name), (u64)c->num * 0x9E3779B97F4A7C15u + 77) | 1; }
void compose_redraw(Composer *c) { if (c->ui) ui_repaint(c->ui); else if (app.ui) ui_repaint(app.ui); }
bool compose_front(Composer *c) { return c->ui && c->ui != app.ui ? true : front == c; }
bool compose_empty(Composer *c) {
    return !recipients(c) && !c->d.files.n && !c->subject.n && editor_empty(c->ed) && !c->f[FL_TO].in.n;
}

static u64 fingerprint(Composer *c) {
    const Draft *d = &c->d;
    u64 h = editor_version(c->ed) * 31 + editor_version(c->sig) * 17 + (c->quote ? editor_version(c->quote) : 0) + (u64)c->quote_gone;
    h = hash_bytes(c->subject.p ? c->subject.p : "", c->subject.n, h);
    for (int f = 0; f < FL_N; f++) {
        const Addrs *a = field_addrs(c, f);
        for (int i = 0; i < a->n; i++) h = hash_bytes(a->v[i].email, strlen(a->v[i].email), h + (u64)f + 1);
        h = hash_bytes(c->f[f].in.p ? c->f[f].in.p : "", c->f[f].in.n, h);
    }
    for (int i = 0; i < d->files.n; i++) h = hash_bytes(d->files.v[i].name, strlen(d->files.v[i].name), h + d->files.v[i].size);
    i64 more[] = {d->plain, d->ask_receipt, d->sign, d->encrypt, d->priority, d->remind_at, d->account, d->files.n};
    h = hash_bytes(more, sizeof more, h);
    return hash_bytes(d->identity ? d->identity : "", d->identity ? strlen(d->identity) : 0, h);
}
u64 compose_state(Composer *c) { return fingerprint(c); }
static void held_look(Composer *c) { // has somebody written on in it? Then it has other words, and gets another name: the older copy may open once more at the next start, and it may not take the place of these
    const u64 now = c->held ? fingerprint(c) : 0;
    if (!c->held_as) c->held_as = now;
    if (!c->held || now == c->held_as) return;
    c->held = 0, free(c->d.mark), c->d.mark = NULL;
    draft_name(&c->d);
}
static void save_later(void *user) {
    Composer *c = of_user(user);
    if (!c) return;
    c->save_timer = 0;
    compose_save(c);
}
void compose_save_soon(Composer *c) { if (!c->save_timer) c->save_timer = loop_timer(1, save_later, as_user(c)); }
void compose_window_gone(void) {
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (c->win) continue;
        // Nobody draws it now, and with that nobody looks whether something is new. Sending goes on by itself
        if (!c->dead && c->seen && fingerprint(c) != c->seen) c->touched = c->dirty = true;
        if (!c->dead && !links_wait(c)) compose_save(c);
        c->ui = NULL;
    }
}
void compose_touch(Composer *c) { c->touched = true; compose_redraw(c); }
// A letter that will be encrypted is never saved in the open: not on the server, only sealed on this computer
void compose_save(Composer *c) {
    if (c->save_timer) { loop_cancel(c->save_timer); c->save_timer = 0; }
    if (!c->dirty) return;
    if (c->sent_at > 0) { compose_save_soon(c); return; } // it is as good as gone. Should it stay after all, its last words are saved then, or the end of the program would wait for that for ever
    held_look(c);
    letter_collect(c);
    keep_write(c);
    c->kept_name = keep_name(c);
    if (!c->held && !c->d.encrypt && account_get(c->d.account) && mail_online()) c->went_out = true;
    c->d.unsent = c->sends || (c->unsent && c->unsent != UNSENT_SAID); // as keep_write has it
    if (!c->held && !c->d.encrypt && !links_wait(c)) draft_save(&c->d); // else it would become a second draft: watch() saves it in a moment
    c->dirty = false;
    c->saved_once = true;
    c->seen = fingerprint(c);
    compose_redraw(c);
}
// Who has what was written last: the disk, the server, or nobody
typedef enum { SAFE, SAVING, NOWHERE } Safety;
static bool only_here(const Composer *c) { return c->d.encrypt || !account_get(c->d.account) || links_wait(c); } // no server is given this one, or not yet
static Safety safety(Composer *c) {
    enum { DISK = 2, SERVER = 20 }; // seconds: the keyring may be asking for its password, the line may be slow
    if (app.demo) return c->dirty ? SAVING : SAFE;
    KeepState disk = keep_state(c->num);
    const bool as_it_was = c->held && keep_has_old(c->num); // nobody has written on in it, and the file that it came out of has all of it: also while the disk is full, and no server is given it before it is closed
    if (disk == KEEP_DONE || as_it_was || (!only_here(c) && draft_safe(&c->d))) c->unsafe = 0;
    else if (!c->unsafe) c->unsafe = now_s();
    double t = c->unsafe ? now_s() - c->unsafe : 0;
    if (!c->dirty && !c->unsafe) return SAFE;
    if (disk == KEEP_BUSY && t < DISK) return SAVING;
    if (!only_here(c) && mail_online() && t < SERVER) return SAVING;
    return c->unsafe ? NOWHERE : SAVING;
}
// Notices what changed, once a frame; a second of rest saves it, five at the most
static void watch(Composer *c) {
    if (c->sent_at <= 0 && !c->sealing) secret_look(c);
    int online = app.demo; // each account comes back by itself, and the files may need one that is later than the rest
    for (int i = 0; i < account_count(); i++) online += account_at(i)->state == ACC_OK;
    if (online > c->online) files_again(c); // also when it was opened just now
    c->online = online;
    if (links_wait(c)) {
        if (links_find(c, false)) c->dirty = true;
        if (!links_wait(c)) compose_save(c);
        else if (c->ui) ui_repaint_in(c->ui, .1);
    } else if (c->saved_once && c->touched && !c->dirty && c->kept_name != keep_name(c)) { // the copy has to know the draft by its new name
        c->kept_name = keep_name(c);
        keep_write(c);
    }
    u64 now = fingerprint(c);
    if (!c->seen) c->seen = now;
    if (now == c->seen) return;
    c->seen = now;
    c->touched = true;
    held_look(c);
    if (window_presses() != c->pressed) c->leaving = 0; // somebody is writing on. What changes by itself, as a file that is there now, does not call the end off: he would sit before a program that does not close
    double t = now_s();
    if (!c->dirty) c->changed_at = t;
    c->dirty = true;
    if (c->save_timer) loop_cancel(c->save_timer);
    c->save_timer = loop_timer(CLAMP(c->changed_at + 5 - t, .05, 1), save_later, as_user(c));
}

static void window_open(Composer *c);
static void move_out(void *user);
static void move_aside(void *user);
static void bring_forward(Composer *c);
static Composer *begin(Draft *d, int under);
Composer *compose_open(Draft *d) {
    if (d->draft_email) for (int i = 0; i < app.composers.n; i++) { // it is open already
        Composer *o = app.composers.v[i];
        if (o->dead || o->d.draft_email != d->draft_email) continue;
        if (*o->d.letter && *d->letter && !str_eq(o->d.letter, d->letter)) { d->draft_email = 0; break; } // another letter, whatever the number says: this one would be thrown away (622)
        draft_free(d);
        *d = (Draft){0};
        if (o->win) win_activate(o->win, NULL);
        else if (o->under) compose_show(o);
        else { if (o->place == PLACE_TAB) o->place = o->back; front = o; o->focus_next = 3; main_in_front(); }
        compose_redraw(o);
        return o;
    }
    return begin(d, 0);
}
static bool came_elsewhere(Composer *c) { // the letter was sent to levan+shop@, and nobody of ours is called that: the answer would show another address, so one sees which (661)
    const Email *e = email_get(c->d.reply_to_email > 0 ? c->d.reply_to_email : c->d.forward_email);
    const Identity *me = letter_identity(c);
    if (!e || !me) return false;
    bool other = false;
    const Addrs *l[] = {&e->to, &e->cc};
    for (int k = 0; k < 2; k++) for (int i = 0; i < l[k]->n; i++) {
        const char *to = l[k]->v[i].email, *plus = to ? strchr(to, '+') : NULL, *at = to ? strrchr(to, '@') : NULL, *mine = strrchr(me->email, '@');
        if (str_ieq(to, me->email)) return false;
        other |= plus && at && mine && plus < at && str_ieq(at, mine) && mine - me->email == plus - to && !strncasecmp(to, me->email, (size_t)(plus - to));
    }
    return other;
}
// The account that a letter was written in is not here any more: it may have been signed in to anew, and then its sender is there, under another number (793). Else the first one
static int account_of_sender(const char *from) {
    for (int way = 0; from && way < 2; way++) for (int i = 0; i < account_count(); i++) { // by its senders; before those have come, by its own address
        const Account *a = account_at(i);
        if (!a->parent && (way ? str_ieq(a->email, from) : draft_sender(&(Draft){.account = a->id, .from = (char *)from}) != NULL)) return a->id;
    }
    return account_count() ? account_at(0)->id : 0;
}
static Composer *begin(Draft *d, int under) {
    Composer *c = xcalloc(1, sizeof *c);
    c->seal_pass.secret = true;
    c->num = ++count;
    c->d = *d;
    *d = (Draft){0};
    c->ui = app.ui;
    if (!account_get(c->d.account)) c->d.account = account_of_sender(c->d.from);
    buf_str(&c->subject, c->d.subject ? c->d.subject : "");
    for (int f = 0; f < FL_N; f++) {
        c->f[f].sel_a = c->f[f].sel_b = -1;
        c->f[f].shown = field_addrs(c, f)->n > 0;
        buf_str(&c->f[f].in, "");
    }
    c->f[FL_TO].shown = true;
    int choices = 0;
    for (int i = 0; i < account_count(); i++) choices += account_at(i)->identities.n;
    c->show_from = choices > 1;
    bool isnew = !c->d.draft_email && !(c->d.mark && *c->d.mark);
    if (letter_nobody(c) || came_elsewhere(c)) c->show_from = true;
    letter_writes(c);
    if (isnew) letter_answers_to(c); else letter_answers_known(c);
    letter_load(c); // a letter without a name has never been kept: it gets the signature
    draft_name(&c->d); // by which its versions are found on the server, also after a crash
    if ((c->d.forward_email && !c->d.draft_email) || c->redirect || (!isnew && letter_answered(c))) letter_unfold(c); // what is passed on is the letter itself; and nobody shall take his answer for lost, or send it unseen (925)
    for (int i = 0; i < c->d.files.n; i++) {
        OutFile *f = &c->d.files.v[i];
        if (!f->type) f->type = xstrdup(compose_type_of(f->name));
        if (!f->blob && !f->error && !f->path && !f->was && !f->data.n) f->error = xstrdup(tr("This file cannot be read")); // it was still being fetched when the letter was closed
    }
    c->saved_once = c->was_draft = c->d.draft_email != 0;
    c->focus_next = !c->d.to.n ? 1 : !c->subject.n ? 2 : 3;
    c->used = now_s();
    vec_push(&app.composers, c);
    c->went_out = !isnew && !c->d.encrypt; // nobody here knows better
    secret_begin(c, isnew);
    // Nothing that was opened is quoted by itself: somebody could send an old encrypted letter of ours as his own, and would get its words back
    const Email *of = email_get(c->d.forward_email > 0 ? c->d.forward_email : c->d.reply_to_email);
    if (of && email_seal(of) == SEALED_YES) c->shut = c->d.forward_email > 0 ? SHUT_PASSED : isnew ? SHUT_UNQUOTED : SHUT_NOT;
    files_from_elsewhere(c);
    files_upload(c);
    if (under) {
        c->under = under, c->ui = NULL;
        c->seen = fingerprint(c); // what is written from now on is news
        return c;
    }
    front = c;
    spell_start();
    if (!app.ui || app_lent()) { c->place = PLACE_WINDOW; window_open(c); } // beside the letter's own window it was begun in
    compose_redraw(c);
    return c;
}
Composer *compose_under(Draft *d, int thread) { return begin(d, thread); }
Composer *compose_under_of(int thread) {
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (thread && c->under == thread && !c->dead && c->sent_at <= 0) return c;
    }
    return NULL;
}
bool compose_under_write(Composer *c, const char *text) {
    if (!text[strspn(text, " \t\r\n")]) {
        open_take_back(c);
        compose_leave(c, false);
        return false;
    }
    editor_set_text(c->ed, text, (int)strlen(text));
    watch(c);
    return true;
}
void compose_under_watch(Composer *c) { watch(c); }
void compose_show(Composer *c) {
    c->under = 0;
    c->focus_next = 3;
    Buf words = {0};
    editor_text(c->ed, &words);
    while (words.n && words.p[words.n - 1] == '\n') words.n--;
    editor_select(c->ed, (int)words.n, (int)words.n); // to be gone on with
    buf_free(&words);
    if (app_lent()) { c->place = PLACE_WINDOW; window_open(c); } // beside the letter's own window
    else bring_forward(c);
    spell_start();
}
static void composer_free(Composer *c) {
    if (c->save_timer) loop_cancel(c->save_timer);
    if (c->send_timer) loop_cancel(c->send_timer);
    if (c->win) { ui_free(c->ui); win_close(c->win); }
    if (c->ed) editor_free(c->ed);
    if (c->sig) editor_free(c->sig);
    if (c->quote) editor_free(c->quote);
    for (int i = 0; i < c->pics.n; i++) { free(c->pics.v[i].key); if (c->pics.v[i].im) image_free(c->pics.v[i].im); }
    vec_free(&c->pics);
    vec_free(&c->taking);
    for (int i = 0; i < c->was.n; i++) free(c->was.v[i].mark);
    vec_free(&c->was);
    for (int f = 0; f < FL_N; f++) buf_free(&c->f[f].in);
    send_problems_free(c);
    vec_free(&c->problems), send_approved_free(c);
    for (int i = 0; i < LINKS; i++) free(c->links[i]);
    free(c->beside), free(c->body_raw), free(c->sig_raw), free(c->quote_raw), free(c->quote_text), free(c->quote_seal), free(c->sig_of), free(c->answers_to), free(c->rich_html), free(c->rich_text);
    buf_free(&c->subject), buf_free(&c->link_text), buf_free(&c->link_url), buf_free(&c->plus);
    buf_free(&c->tpl_search), buf_free(&c->tpl_name), buf_free(&c->pick_time), pass_forget(c);
    draft_free(&c->d);
    free(c);
}
// Never inside of a frame: something up the stack may still be looking at it
static void bury(void *user) {
    (void)user;
    for (int i = app.composers.n - 1; i >= 0; i--) {
        Composer *c = app.composers.v[i];
        if (!c->dead) continue;
        vec_del(&app.composers, i);
        composer_free(c);
    }
    if (app.ui) ui_repaint(app.ui);
}
// Thrown away, but for as long as "Undo" is showing it can come back
typedef struct { int num, timer; Draft d; int email; const char *mark; double at; } Binned; // email: the draft it was, which undoing the action named mark brings back
static Vec(Binned) bin;
static void bin_empty(void *user) { // user NULL: all of it
    for (int i = bin.n - 1; i >= 0; i--) {
        if (user && bin.v[i].num != (int)(intptr_t)user) continue;
        if (!user) loop_cancel(bin.v[i].timer);
        // Nobody can undo it any more. Of a letter that was taken back the sealed copies of its files stood under its own names, and were left for that (keep_drop). A dead one may be closed and kept: the program ends
        bool wanted = false;
        for (int k = 0; k < app.composers.n && !wanted; k++) wanted = draft_has_copies(&app.composers.v[k]->d, bin.v[i].d.letter);
        for (int k = 0; k < bin.n && !wanted; k++) wanted = k != i && draft_has_copies(&bin.v[k].d, bin.v[i].d.letter);
        if (!wanted) mail_back_gone(bin.v[i].d.letter);
        draft_free(&bin.v[i].d);
        vec_del(&bin, i);
    }
    if (!bin.n) vec_free(&bin);
}
static void bring_again(void *user) {
    for (int i = 0; i < bin.n; i++) {
        if (bin.v[i].num != (int)(intptr_t)user) continue;
        Draft d = bin.v[i].d;
        char what[200];
        if (bin.v[i].email && act_last() == bin.v[i].mark && act_undo(what, sizeof what)) d.draft_email = bin.v[i].email;
        toasts_gone(bring_again);
        loop_cancel(bin.v[i].timer);
        vec_del(&bin, i);
        Composer *c = compose_open(&d);
        if (c) c->dirty = true, compose_save(c);
        return;
    }
}
static bool has_keys(Composer *c) { // the keyboard is in one of its lines
    static const char *const in[] = {"to", "cc", "bcc", "reply", "subject", "letter", "signature", "quote"};
    for (int i = 0; c->ui && i < COUNT(in); i++) if (ui_has_focus(c->ui, comp_id(c, in[i]))) return true;
    return false;
}
void compose_step_back(Composer *c) { // the keyboard goes to the next letter, or to the window behind
    if (front != c) return;
    const bool keys = has_keys(c);
    front = NULL;
    if (!keys && app.ui && ui_typing(app.ui)) return; // a search, another program's question: the keyboard is there, and stays
    for (int i = 0; i < app.composers.n; i++) {
        Composer *o = app.composers.v[i];
        if (o != c && !o->dead && !o->win && !o->under && o->place != PLACE_TAB && o->sent_at <= 0) front = o;
    }
    if (front && !front->focus_next) front->focus_next = 3;
    else if (!front && app.ui && c->ui == app.ui) ui_focus(app.ui, 0);
}
void compose_step_up(Composer *c) { c->hushed = 0; bring_forward(c); }
bool compose_busy(const Composer *c) {
    for (int i = 0; i < app.composers.n; i++) {
        const Composer *o = app.composers.v[i];
        if (o != c && !o->dead && !o->under && o->place != PLACE_TAB && o->sent_at <= 0) return true;
    }
    if (app.setup_open || app.settings_open || app.palette_open || app.shortcuts_open) return true;
    return app.ui && !app.locked && (ui_covered(app.ui) || // the lock and its field are nothing that somebody does
                                      (ui_typing(app.ui) && !(c && has_keys((Composer *)c))));
}
bool compose_typing(Composer *c) { return c->pressed != window_presses() && window_still() < 1 && window_last(c->ui) && has_keys(c); }
static const char *title_of(Composer *c);
static const char *speaks_of(Composer *c) { // what has happened, in a line
    const char *why = c->asking ? keep_trouble(c->num) : c->checking && c->problems.n ? c->problems.v[0].title : c->seal_ask && !crypt_asks_pass(c->seal_error) ? c->seal_error : NULL;
    static char said[900];
    Arena words = {0};
    snprintf(said, sizeof said, c->asking ? tr("“%.120s” is still open.") : tr("“%.120s” was not sent yet."), arena_clip(&words, title_of(c), 120));
    arena_free(&words);
    if (why) { const size_t n = strlen(said); snprintf(said + n, sizeof said - n, " %.700s", why); }
    return said;
}
static void turn(void *user);
static void turn_gone(void) {
    for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i]->win) ui_toast_drop(app.composers.v[i]->ui, turn);
    toasts_gone(turn);
}
static void turn(void *user) { // "Open" was pressed
    Composer *c = of_user(user);
    turn_gone();
    if (c) compose_step_up(c);
}
static void turn_clicked(const char *action, const char *token, const char *reply, void *user) {
    (void)action, (void)reply;
    const Composer *c = of_user(user);
    if (c && c->win) win_activate(c->win, token);
    else app_raise(token);
    turn(user);
}
static bool asks(const Composer *c) { return c->checking || c->seal_ask || c->asking; }
static bool turn_told(Composer *c) { // where the person is. False: there is no place for it
    c->told = true;
    const char *said = speaks_of(c);
    UI *at = app.ui;
    for (int i = 0; i < app.composers.n; i++) if (app.composers.v[i]->win && window_last(app.composers.v[i]->ui)) at = app.composers.v[i]->ui;
    if (at) ui_toast_for(at, said, tr("Open"), 30, turn, as_user(c));
    if (app_in_front() || (at && at != app.ui)) return true;
    const char *actions[] = {"default", tr("Show"), NULL};
    const bool shows = cfg.notify_shows > 0;
    return notify(&(Note){.title = shows ? said : tr("The letter was not sent"), .body = "", .icon = brand_image(BRAND_APP, 128), .actions = actions, .urgent = true}, turn_clicked, as_user(c)) || at;
}
static void turn_look(void *user) {
    Composer *c = of_user(user);
    if (!c || !c->hushed) return;
    if (c->sent_at > 0 || (c->asks && !asks(c))) { c->hushed = 0, turn_gone(), compose_redraw(c); return; } // it has been answered
    if (app.locked) { // on the lock nothing names a letter. All of it is said when it is open again
        if (!c->told_locked && !app_in_front()) notify(&(Note){.title = c->asking ? tr("Fosta is locked") : tr("The letter was not sent"), .body = tr("Unlock it in the main window."), .icon = brand_image(BRAND_APP, 128)}, turn_clicked, user);
        if (c->told) turn_gone();
        c->told = false, c->told_locked = true;
        loop_timer(.25, turn_look, user);
        return;
    }
    const bool there = c->win && !window_last(c->ui), others = !c->win && c->leaving != LEAVE_QUIT && compose_busy(c); // a question in its own window takes nothing from the others
    if (!others && (c->win || app.ui) && (there || window_still() >= (has_keys(c) ? 1 : 2))) {
        if (there && !c->told) turn_told(c); // its window is not raised: whoever is in another one, or in another program, goes on there
        else if (!there) turn_gone();
        c->hushed = 0, c->woke = c->typed = now_s();
        if (c->win) { ui_repaint(c->ui); return; }
        Composer *was = front;
        bring_forward(c);
        c->focus_next = 0;
        if (!c->asks) front = was, ui_toast(app.ui, speaks_of(c), NULL, NULL, NULL); // only to be seen, and no question says why it stands there
        return;
    }
    if (!c->told && !there && (others || !app.ui || now_s() - c->hushed > 3)) {
        if (!turn_told(c)) { compose_step_up(c); return; } // no window, and nobody who would show it: then it opens one
        if (others && !c->under) { // its tab shows it
            if (c->place != PLACE_TAB) c->back = c->place, c->place = PLACE_TAB;
            if (front == c) front = NULL;
        }
        compose_redraw(c);
    }
    loop_timer(.1, turn_look, user);
}
void compose_speaks(Composer *c) {
    if (c->hushed) return;
    if (c->pressed == window_presses() && !app.locked) { bring_forward(c); return; } // he has pressed Send, and waits
    c->hushed = now_s(), c->told = c->told_locked = false, c->asks = asks(c);
    loop_post(turn_look, as_user(c));
    compose_redraw(c);
}
void compose_unsent(Composer *c) { c->pressed = window_presses() - 1; compose_speaks(c); }
void compose_early(Composer *c, UI *ui) {
    if (!c->woke) return;
    if (now_s() - c->woke > .8 && now_s() - c->typed > .5) { c->woke = 0; return; }
    int n;
    Event *e = ui_events(ui, &n);
    for (int i = 0; i < n; i++) {
        if (e[i].type == EV_KEY && e[i].down) e[i].key = KEY_NONE, c->typed = now_s();
        else if (e[i].type == EV_TEXT || e[i].type == EV_PREEDIT) e[i].text = "", c->typed = now_s();
    }
}
Composer *compose_aside(Draft *d) {
    Composer *was = front, *c = compose_open(d);
    if (c == was) return c;
    if (!c->win) c->place = PLACE_TAB, c->back = PLACE_DOCK;
    front = was;
    return c;
}
void compose_leave(Composer *c, bool keep) {
    if (c->dead) return;
    if (keep) {
        for (int f = 0; f < FL_N; f++) field_commit(c, f);
        held_look(c);
        if (c->held) c->dirty = true, c->d.rev = c->held - 1, c->held = 0; // as it is, and by the name and the number that it has each time
        if (c->dirty || (c->touched && !c->saved_once)) { c->dirty = true; compose_save(c); }
    }
    if (c->save_timer) { loop_cancel(c->save_timer); c->save_timer = 0; }
    if (keep) draft_save_now(&c->d); // and not in a second: its copy goes as soon as nothing waits for the disk, and then the order has to stand there
    // Else its only copy waits for the next start. Without the key of our files the engine forgets drafts as well
    if (!keep || !(c->let_go || only_here(c) || c->unsent == UNSENT_LEFT || (mail_locked() && !draft_safe(&c->d)))) keep_drop(c->num);
    c->dead = true;
    compose_step_back(c);
    loop_post(bury, NULL);
}
static void bring_forward(Composer *c) {
    if (c->win) { win_activate(c->win, NULL); ui_repaint(c->ui); return; }
    if (!app.ui) app_raise(NULL);
    if (c->under) c->under = 0, c->focus_next = 3;
    if (c->place == PLACE_TAB) c->place = c->back == PLACE_TAB ? PLACE_DOCK : c->back;
    front = c;
    if (app.ui) ui_repaint(app.ui);
}
// Leaving waits until there is a copy of the letter. When there will be none the person is asked, and decides
// The letter closed last: people press Esc for many reasons, so it opens again as it was
static struct { int email, from, to, focus; Place place; const char *before; double at; } closed; // before: what undo would have taken back then
static void remember(Composer *c) {
    closed.email = c->d.draft_email;
    editor_selection(c->ed, &closed.from, &closed.to);
    closed.focus = c->ui && ui_has_focus(c->ui, comp_id(c, "subject")) ? 2 : c->ui && ui_has_focus(c->ui, comp_id(c, "to")) ? 1 : 3;
    closed.place = c->place == PLACE_TAB ? c->back : c->place;
    closed.before = act_last();
    closed.at = now_s();
}
static void open_again(void *user) {
    Draft d;
    if (!closed.email || closed.email != (int)(intptr_t)user || !draft_from_email(closed.email, &d)) return;
    closed.email = 0;
    toasts_gone(open_again);
    Composer *c = compose_open(&d);
    editor_select(c->ed, closed.from, closed.to);
    c->focus_next = closed.focus;
    c->scroll_caret = true;
    if (c->win) return;
    if (closed.place == PLACE_WINDOW) loop_post(move_out, as_user(c));
    else c->place = closed.place;
}
void closed_check(void) {
    if (!closed.email || email_get(closed.email)) return;
    closed.email = 0;
    toasts_gone(open_again);
}
static void leave_now(Composer *c, int how) {
    if (how == LEAVE_QUIT) { app_quit(); return; }
    remember(c);
    compose_leave(c, true);
    if (!closed.email) closed.email = c->d.draft_email; // one that came back older goes among the drafts only now (Composer.held)
    if (app.ui && closed.email) ui_toast(app.ui, tr("Kept in Drafts"), tr("Open again"), open_again, (void *)(intptr_t)closed.email);
}
// Right after a letter was sent, closed or thrown away, undoing means the letter: the one of them that was last
static void undo_key(UI *ui) {
    enum { SECONDS = 60 };
    if (ui_typing(ui)) return;
    if (closed.email && (act_last() != closed.before || now_s() - closed.at > SECONDS)) closed.email = 0;
    const Binned *b = bin.n && bin.v[bin.n - 1].mark == act_last() ? &bin.v[bin.n - 1] : NULL;
    double was_sent = sent_undoable(), was_closed = closed.email ? closed.at : 0, was_binned = b ? b->at : 0, last = MAX(was_sent, MAX(was_closed, was_binned));
    if (last <= 0 || !ui_key(ui, 'z', MOD_CTRL)) return;
    if (last == was_sent) sent_undo();
    else if (last == was_closed) open_again((void *)(intptr_t)closed.email);
    else bring_again((void *)(intptr_t)b->num);
}
static void leaving_look(void *user) {
    Composer *c = of_user(user);
    if (!c || !c->leaving) { if (c) c->asking = false; return; }
    Safety is = safety(c);
    int how = c->leaving;
    if (is == SAFE) { c->leaving = 0, c->asking = false; leave_now(c, how); return; }
    if (is == NOWHERE && !c->asking) { c->asking = true; compose_speaks(c); }
    loop_timer(.1, leaving_look, user);
}
static void leave_when_safe(Composer *c, int how) {
    bool waits = c->leaving != 0; // its timer runs
    c->leaving = how, c->pressed = window_presses();
    if (!waits) c->unsafe = 0; // a moment more for the disk and the server
    keep_try_again();
    if (keep_state(c->num) == KEEP_FAILED) keep_write(c); // there may be room by now
    if (!waits) loop_post(leaving_look, as_user(c));
    compose_redraw(c);
}
static void quit_again(void *user) { (void)user; app_quit(); } // not in the middle of a frame
static void leaving_view(Composer *c, UI *ui) {
    if (!c->asking || c->hushed) return;
    bool quit = c->leaving == LEAVE_QUIT;
    int say = ui_confirm(ui, comp_id(c, "lost-ask"), &c->asking, keep_trouble(c->num),
                         quit ? tr("No copy of this letter could be kept. If you quit now, it is lost.") : tr("No copy of this letter could be kept. If you close it now, it is lost."),
                         quit ? tr("Quit without saving") : tr("Close without saving"), true);
    if (!say) return;
    int how = c->leaving;
    c->leaving = 0, c->asking = false;
    if (say == 1 && how == LEAVE_QUIT) c->let_go = true, loop_post(quit_again, NULL);
    else if (say == 1) compose_leave(c, true);
    else for (int i = 0; i < app.composers.n; i++) app.composers.v[i]->let_go = app.composers.v[i]->quits = false;
}

// Drafts would show it to the server: a letter to be encrypted lies ready as a tab instead, and so does one without an account
static void put_aside(Composer *c) {
    for (int f = 0; f < FL_N; f++) field_commit(c, f);
    c->dirty = true;
    compose_save(c);
    keep_flush(.1);
    if (c->win) loop_post(move_aside, as_user(c));
    else if (c->place != PLACE_TAB) c->back = c->place, c->place = PLACE_TAB;
    if (front == c) front = NULL;
    const char *why = keep_state(c->num) != KEEP_DONE && !app.demo ? keep_trouble(c->num)
                    : c->d.encrypt && open_left(c) ? open_left(c)
                    : c->d.encrypt ? tr("Kept on this computer only, because it will be encrypted") : tr("Kept on this computer until there is an account");
    if (c->d.encrypt) encrypt_chosen(c); // that is what it says
    if (app.ui) ui_toast(app.ui, why, NULL, NULL, NULL), ui_focus(app.ui, 0), ui_repaint(app.ui);
}
static void close_letter(Composer *c);
static void closing_look(void *user) {
    Composer *c = of_user(user);
    if (!c || !c->closing) return;
    if (parts_coming(c)) { loop_timer(.1, closing_look, user); return; }
    c->closing = false;
    if (fingerprint(c) != c->seen) c->dirty = true;
    close_letter(c);
}
static void close_letter(Composer *c) {
    if (c->sent_at > 0) { sent_now(c); return; } // it is sent already, only the postmark was still landing
    if (c->sends && c->place != PLACE_TAB) { // the same, for the person: it waits for a file, or is being signed. It goes on aside, and its tab, closed as well, makes a draft of it (1001)
        if (c->win) loop_post(move_aside, as_user(c)); else c->back = c->place, c->place = PLACE_TAB;
        if (front == c) front = NULL;
        if (app.ui) ui_focus(app.ui, 0);
        if (app.ui && c->wait_files && !c->wait_look) ui_toast(app.ui, tr("It goes as soon as its files are there."), NULL, NULL, NULL);
        return;
    }
    if (links_find(c, true)) c->dirty = true;
    bool nothing = compose_empty(c) && (c->quote_gone || !c->touched) && !c->saved_once;
    if (nothing || (!c->touched && !c->saved_once)) { draft_discard(&c->d); compose_leave(c, false); return; }
    if (only_here(c)) { put_aside(c); return; }
    if (!c->touched) { compose_leave(c, true); return; }
    if (parts_coming(c)) { if (!c->closing) c->closing = true, c->pressed = window_presses(), loop_timer(.1, closing_look, as_user(c)); return; }
    if (parts_lost(c)) { compose_speaks(c); return; } // the next time it closes
    for (int f = 0; f < FL_N; f++) field_commit(c, f);
    if (c->dirty || !c->saved_once) { c->dirty = true; compose_save(c); }
    else if (keep_bare(c->num)) keep_write(c); // is the original still there?
    keep_flush(.1);
    if (safety(c) == SAFE) leave_now(c, LEAVE_CLOSE);
    else leave_when_safe(c, LEAVE_CLOSE);
}
static void throw_away(Composer *c) {
    if (c->sent_at > 0) return;
    if (compose_empty(c)) { draft_discard(&c->d); compose_leave(c, false); return; }
    // The copy that undoing opens again
    letter_collect(c);
    Draft copy;
    draft_copy(&copy, &c->d); // all of it: a large file is in no JSON (634)
    free(copy.sealed), copy.sealed = NULL;
    copy.id = copy.draft_email = 0;
    void *user = as_user(c);
    int email = c->d.draft_email;
    const char *before = act_last();
    closed.email = 0;
    draft_discard(&c->d);
    compose_leave(c, false);
    if (act_last() == before) email = 0;
    if (!app.ui) { draft_free(&copy); return; }
    enum { SECONDS = 10 };
    vec_push(&bin, ((Binned){(int)(intptr_t)user, loop_timer(SECONDS + 1, bin_empty, user), copy, email, act_last(), now_s()}));
    ui_toast_for(app.ui, tr("Threw the letter away"), tr("Undo"), SECONDS, bring_again, user);
}
void compose_drop(Composer *c) { throw_away(c); }
static void fading_end(void);
// What was sent, and has neither left nor found room on the disk: no letter is open to ask in, so the window asks
static struct { bool asking, let_go; double since; int timer; u64 when; } post; // when: of what was done until then the disk is asked whether it is certain (mail_certain)
static bool post_safe(void) {
    if (app.demo || !mail_pending()) return true;
    if (!post.when) post.when = mail_certain_when();
    if (mail_kept() && mail_certain(post.when) > 0) return true; // written is not enough: he ends the program, and switches the computer off
    bool asked = false, sent = false;
    for (int i = 0; i < app.composers.n; i++) asked |= app.composers.v[i]->let_go && !only_here(app.composers.v[i]);
    for (int i = 0; i < outbox_count(); i++) { int is = outbox_at(i).state; sent |= is == 0 || is == 1; }
    return asked && !sent; // who lets an open letter go lets its drafts go as well, however many of them wait. A letter that was sent is another matter
}
static void post_look(void *user) {
    (void)user;
    enum { WAIT = 2 }; // files of letters are being copied, and what can go goes
    post.timer = 0;
    if (!post.since) return;
    if (post_safe()) { post.since = 0, post.asking = false; post.let_go = true, app_quit(), post.let_go = false; return; }
    if (!post.asking && now_s() - post.since > WAIT) {
        post.asking = true;
        if (!app.ui) app_raise(NULL);
        if (app.ui) ui_repaint(app.ui);
    }
    post.timer = loop_timer(.1, post_look, NULL);
}
static void post_view(UI *ui) {
    if (!post.asking) return;
    int say = ui_confirm(ui, ui_id(ui, "post-ask"), &post.asking, tr("Not sent yet"),
                         tr("A letter or a change has not reached the server, and no copy could be kept. If you quit now, it is lost."), tr("Quit without saving"), true);
    if (!say) return;
    post.since = 0, post.asking = false, post.when = 0;
    if (say == 1) post.let_go = true, loop_post(quit_again, NULL);
}
static bool at_stake(Composer *c) { return !c->dead && !c->let_go && !app.demo && (c->touched || c->unsent == UNSENT_LEFT || only_here(c)) && !(compose_empty(c) && !c->saved_once); }
void compose_let_go(void) {
    for (int i = 0; i < app.composers.n; i++) compose_leave(app.composers.v[i], false);
    bin_empty(NULL);
    keep_flush(1); // what is being written just now
}
// Who presses Send and quits has sent it, for all he knows. While it is still being signed or encrypted, or waits for a file, the end waits for it, but not for long (778)
static void rest_look(void *user) { *(int *)user = 0; app_quit(); }
bool compose_send_rest(bool waits) {
    enum { SECONDS = 5, ANOTHER = 60 };
    static double since;
    static int timer;
    bool any = false;
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (!c->dead && c->sent_at > 0) keep_flush(1), sent_now(c);
        any |= !c->dead && c->sends;
    }
    if (any && waits) {
        if (!since || now_s() - since > ANOTHER) since = now_s(); // it was not left after all, back then
        if (now_s() - since < SECONDS) {
            for (int i = 0; i < app.composers.n; i++) app.composers.v[i]->quits |= app.composers.v[i]->sends;
            if (!timer) timer = loop_timer(.1, rest_look, &timer);
            return false;
        }
    }
    since = 0;
    for (int i = 0; i < app.composers.n; i++) { // also what has a question that nobody has seen yet
        Composer *c = app.composers.v[i];
        if (c->dead || !(c->sends || c->unsent == UNSENT_ASKS)) continue;
        c->unsent = UNSENT_LEFT, c->sends = false;
        c->sent_at = 0, c->dirty = true; // a letter like the others
    }
    return true;
}
bool compose_close_all(void) {
    // Leave no sooner than each letter has a copy, or the person lets it go
    if (!compose_send_rest(true)) return false;
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (!at_stake(c)) continue;
        for (int f = 0; f < FL_N; f++) field_commit(c, f);
            if (c->dirty || !c->saved_once) { c->dirty = true; compose_save(c); }
            else if (keep_bare(c->num)) keep_write(c);
    }
    keep_flush(.5);
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (!at_stake(c) || safety(c) == SAFE) continue;
        leave_when_safe(c, LEAVE_QUIT);
        return false;
    }
    if (!post.since) post.when = 0; // asked anew: of all that has been done by now
    if (!post.let_go && !post_safe()) {
        if (!post.since) post.since = now_s();
        if (!post.timer) post.timer = loop_timer(.02, post_look, NULL);
        return false;
    }
    if (post.timer) loop_cancel(post.timer), post.timer = 0;
    post.since = 0, post.asking = false, post.when = 0;
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (!c->dead) {
            if (compose_empty(c) && !c->saved_once) compose_leave(c, false);
            else compose_leave(c, true);
        }
    }
    keep_flush(1);
    bin_empty(NULL);
    fading_end();
    while (app.composers.n) { composer_free(app.composers.v[0]); vec_del(&app.composers, 0); }
    front = NULL;
    return true;
}

// ── A window of its own ─────────────────────────────────────────
static void draw_window(Composer *c);
static void close_due(void *user) {
    Composer *c = of_user(user);
    if (c && c->win && ui_finish(c->ui, close_due, user)) close_letter(c); // what was typed before it, Ctrl+Enter too, comes first
}
static void window_event(Window *w, const Event *e, void *user) {
    Composer *c = of_user(user);
    if (!c || c->win != w) return;
    if (e->type == EV_CLOSE) { loop_post(close_due, user); return; }
    window_pressed(c->ui, e);
    if (e->type != EV_FRAME) { if (!app.locked || e->type == EV_RESIZE) ui_event(c->ui, e); return; }
    draw_window(c);
}
// The app lock covers these windows as well; nobody tells us when it falls, so we look
static void lock_look(void *user) {
    Composer *c = of_user(user);
    if (!c || !c->win) return;
    if (app.locked != c->lock_shown) ui_repaint(c->ui);
    loop_timer(app.locked ? .25 : 1, lock_look, user);
}
static const char *title_of(Composer *c) {
    if (c->subject.n) return c->subject.p;
    if (c->d.forward_email) return tr("Forwarded letter");
    if (c->d.reply_to_email) return tr("Reply");
    return tr("New letter");
}
static void window_open(Composer *c) {
    c->win = win_open(title_of(c), 760, 820, 360, 420, window_event, as_user(c));
    c->ui = ui_new(c->win);
    c->ui->reduce_motion = cfg.reduce_motion;
    c->ui->text_scale = cfg.text_scale > 0 ? cfg.text_scale : 1;
    c->focus_next = 3;
    win_redraw(c->win);
    if (lock_enabled()) loop_timer(1, lock_look, as_user(c));
}
static void move_out(void *user) {
    Composer *c = of_user(user);
    if (!c || c->win) return;
    c->place = PLACE_WINDOW;
    window_open(c);
    if (front == c) front = NULL;
    if (app.ui) { ui_focus(app.ui, 0); ui_repaint(app.ui); }
}
static void move_aside(void *user) {
    Composer *c = of_user(user);
    if (!c || !c->win || !ui_finish(c->ui, move_aside, user)) return;
    ui_free(c->ui);
    win_close(c->win);
    c->win = NULL, c->ui = app.ui, c->place = PLACE_TAB, c->back = PLACE_DOCK;
    if (app.ui) ui_repaint(app.ui);
}
static void move_in(void *user) {
    Composer *c = of_user(user);
    if (!c || !c->win) return;
    if (!app.ui) app_raise(NULL);
    if (!app.ui) return;
    ui_take_over(app.ui, c->ui); // what was typed behind the click goes on in the letter
    ui_free(c->ui);
    win_close(c->win);
    c->win = NULL, c->ui = app.ui, c->place = PLACE_DOCK, c->focus_next = 3;
    front = c;
    ui_repaint(app.ui);
}

// ── The sheet ───────────────────────────────────────────────────
typedef struct { float margin, stamp_w, stamp_h, radius; bool strip; } Look;

static bool bar_shown(Composer *c) {
    const char *said = setting_get("compose.format_bar");
    if (c->d.plain) return false;
    return said ? str_eq(said, "yes") : c->place == PLACE_LARGE || c->place == PLACE_WINDOW;
}
static void bar_toggle(Composer *c) { setting_set("compose.format_bar", bar_shown(c) ? "no" : "yes"); }

static void strip_view(Composer *c, UI *ui, Rect r, float margin) {
    const Theme *t = ui->t;
    bool own = c->win != NULL, large = c->place == PLACE_LARGE;
    Id id = comp_id(c, "strip");
    Hit h = ui_hit(ui, id, r);
    if (own) {
        if (h.dragging) win_start_move(c->win);
        if (h.double_clicked) win_toggle_maximize(c->win);
    } else if (h.double_clicked) c->place = large ? PLACE_DOCK : PLACE_LARGE;
    Rect b = {r.x + r.w - margin - 22, r.y + 6, 28, 28}; // the drawing, not the button, ends where the column does
    if (ui_icon_button(ui, comp_id(c, "close"), b, IC_CLOSE, tr("Close and keep the draft|esc"), BTN_SMALL)) close_letter(c);
    b.x -= 30;
    if (own) {
        if (ui_icon_button(ui, comp_id(c, "dock"), b, IC_COLLAPSE, tr("Back into the main window"), BTN_SMALL)) loop_post(move_in, as_user(c));
    } else {
        if (ui_icon_button(ui, comp_id(c, "window"), b, IC_WINDOW, tr("Open in a new window"), BTN_SMALL)) loop_post(move_out, as_user(c));
        if (app.ui->w >= 640) b.x -= 30;
        if (app.ui->w >= 640 && ui_icon_button(ui, comp_id(c, "enlarge"), b, large ? IC_COLLAPSE : IC_EXPAND, large ? tr("Make smaller") : tr("Enlarge"), BTN_SMALL)) {
            c->place = large ? PLACE_DOCK : PLACE_LARGE;
            c->scroll_caret = true;
        }
        b.x -= 30;
        if (ui_icon_button(ui, comp_id(c, "minimise"), b, IC_MINUS, tr("Put aside"), BTN_SMALL)) { c->back = c->place; c->place = PLACE_TAB; }
    }
    char title[400];
    const Email *re = c->d.reply_to_email ? email_get(c->d.reply_to_email) : NULL;
    char words[400];
    if (re && recipients(c)) snprintf(title, sizeof title, tr("Reply to %s"), answer_words(re, &c->d.to, &c->d.cc, &c->d.bcc, words));
    else if (re) snprintf(title, sizeof title, "%s", tr("Reply"));
    else snprintf(title, sizeof title, "%s", c->redirect ? tr("Redirected letter") : c->d.forward_email ? tr("Forwarded letter") : c->was_draft ? tr("Draft") : tr("New letter"));
    ui_text(ui, (Rect){r.x + margin, r.y, b.x - r.x - margin - 8, r.h}, T_BODY_MED, t->text2, -1, title);
    ui_access(ui, comp_id(c, "title"), (Rect){r.x + margin, r.y, b.x - r.x - margin - 8, r.h}, "heading", title, NULL);
}

// What was switched on for this letter, each with a cross to switch it off
static float options_view(Composer *c, UI *ui, float x0, float y, float w, bool draw) {
    Draft *d = &c->d;
    struct { Icon ic; char text[160]; Color col; int what; } o[8];
    int n = 0;
    const Theme *t = ui->t;
    char when[80];
    if (d->priority) o[n].ic = d->priority > 0 ? IC_WARNING : IC_ARROW_DOWN, o[n].col = d->priority > 0 ? t->warn : 0, o[n].what = 1,
                     snprintf(o[n].text, 160, "%s", d->priority > 0 ? tr("Important") : tr("Not urgent")), n++;
    if (d->sign) o[n].ic = IC_SIGNATURE, o[n].col = 0, o[n].what = 2, snprintf(o[n].text, 160, "%s", tr("Signed")), n++;
    // It takes a moment to look, and mostly nothing was encrypted: a mark that comes and goes would only startle. Nothing leaves this computer meanwhile
    const bool looks = c->guess == GUESS_LOOKS && now_s() - c->guess_since < 1;
    if (looks) ui_repaint_in(ui, .25);
    if (d->encrypt && !looks) {
        const Addr *missing = NULL;
        bool ok = !recipients(c) || can_encrypt(c, &missing);
        o[n].ic = ok ? IC_LOCK : IC_UNLOCK, o[n].col = ok ? 0 : t->warn, o[n].what = 3;
        if (ok) snprintf(o[n].text, 160, "%s", tr("Encrypted"));
        else if (missing && c->advice >= AC_DOUBTFUL) snprintf(o[n].text, 160, "%s", tr("Not encrypted yet"));
        else if (missing && key_withdrawn(missing->email)) snprintf(o[n].text, 160, "%s", tr("Certificate withdrawn")); // whose: behind the mark, and when it is sent
        else if (missing) snprintf(o[n].text, 160, tr("%s has no key"), person_name(missing->email, missing->name));
        else snprintf(o[n].text, 160, "%s", tr("Some use OpenPGP, others S/MIME"));
        n++;
    }
    if (d->ask_receipt) o[n].ic = IC_READ, o[n].col = 0, o[n].what = 4, snprintf(o[n].text, 160, "%s", tr("Asks for a receipt")), n++;
    if (d->remind_at) {
        time_words(when, sizeof when, d->remind_at);
        o[n].ic = IC_BELL, o[n].col = 0, o[n].what = 5, snprintf(o[n].text, 160, tr("Reminds you %s"), when), n++;
    }
    if (d->encrypt && !looks && c->advice >= AC_DOUBTFUL && !can_encrypt(c, NULL))
        o[n].ic = IC_KEY, o[n].col = t->warn, o[n].what = 7, snprintf(o[n].text, 160, "%s", tr("Use their keys")), n++;
    if (c->advice == AC_SUGGEST && !c->advice_off && !d->encrypt)
        o[n].ic = IC_LOCK, o[n].col = t->ok, o[n].what = 6, snprintf(o[n].text, 160, "%s", tr("You can encrypt this letter")), n++;
    if (!n) return 0;
    float x = x0, h = 32;
    for (int i = 0; i < n; i++) {
        float cw = MIN(ceilf(text_width_l(ui->d, ui_type(ui, T_SMALL), o[i].text, -1)) + 52, 280);
        if (x > x0 && x + cw > x0 + w) x = x0, h += 30;
        if (draw) {
            bool close = false;
            Hit hit;
            cw = ui_chip(ui, comp_id(c, arena_printf(&ui->frame, "option-%d", o[i].what)), x, y + h - 30, o[i].ic, o[i].text, o[i].col, o[i].what != 7, &hit, &close);
            if (hit.clicked && !close && (o[i].what == 2 || o[i].what == 3)) ui_popup_open(ui, comp_id(c, "keys"), rect(x, y + h - 30, cw, 24));
            if (hit.clicked && !close && o[i].what >= 6) advice_take(c);
            if (close) {
                if (o[i].what == 6) c->advice_off = true;
                if (o[i].what == 1) d->priority = 0;
                if (o[i].what == 2) d->sign = false;
                if (o[i].what == 3) encrypt_off(c);
                if (o[i].what == 4) d->ask_receipt = false;
                if (o[i].what == 5) d->remind_at = 0;
                compose_touch(c);
            }
        }
        x += cw + 6;
    }
    return h;
}

// What has to be known about this letter, in plain words beside the switch that it is about; waved away it stays away until it says something else
typedef struct { const char *text, *id; bool warns; } LetterNote;
static void unsent_read(void *user) { // once: the next start has nothing to say any more
    Composer *c = of_user(user);
    if (c && c->unsent == UNSENT_SAY) c->unsent = UNSENT_SAID, keep_write(c);
}
static int notes_of(const Composer *c, UI *ui, LetterNote v[5]) {
    int n = 0;
    if (letter_rough(c)) v[n++] = (LetterNote){tr("Only the words of this letter can be shown here. It keeps its looks and pictures until you change them."), "rough", true};
    if (c->unsent >= UNSENT_SAY) v[n++] = (LetterNote){tr("This letter was not sent: Fosta closed before it could go."), "unsent", true};
    const char *secret = compose_secret_note(c);
    if (c->d.encrypt && !can_encrypt(c, NULL)) secret = NULL; // the mark above says who has no key
    if (secret && hash_str(secret) != c->note_off) v[n++] = (LetterNote){arena_strndup(&ui->frame, secret, strlen(secret)), "secret", true};
    if (c->said_before && c->d.encrypt) v[n++] = (LetterNote){tr("What was saved before may stay with your mail provider for a while. For a secret letter, switch Encrypt on first."), "before", false};
    if (c->shut == SHUT_UNQUOTED) v[n++] = (LetterNote){tr("What was encrypted in the original letter is not quoted. To quote from it, mark words there and choose Reply to the selection."), "unquoted", false};
    if (c->shut == SHUT_PASSED) v[n++] = (LetterNote){tr("The original letter goes along encrypted. The recipient probably cannot open it."), "passed", true};
    return n;
}
static float notes_view(Composer *c, UI *ui, float x, float y, float w, bool draw) {
    LetterNote v[5];
    // Body, signature and quotation are one letter: what has not been loaded of them is said once
    float h = editor_late_bar(ui, comp_id(c, "late"), comp_id(c, "letter"), (Editor *[]){c->ed, c->sig, c->quote}, 3, (Rect){x, y + 10, w, 0}, true, draw);
    if (draw && c->unsent == UNSENT_SAY && !c->unsent_shown) c->unsent_shown = true, loop_timer(2, unsent_read, as_user(c)); // a program that is killed right after its start has told nobody
    for (int i = 0, n = notes_of(c, ui, v); i < n; i++) {
        Rect r = {x + 24, y + h + 10, w - 24 - 32, 0};
        r.h = dl_paragraph(NULL, ui_type(ui, T_SMALL), r, 18, 40, 0, v[i].text, -1);
        h += r.h + 10;
        if (!draw) continue;
        const Theme *t = ui->t;
        dl_icon(ui->d, v[i].warns ? IC_WARNING : IC_INFO, x, r.y + 1, 16, v[i].warns ? t->warn : t->text2);
        dl_paragraph(ui->d, ui_type(ui, T_SMALL), r, 18, 40, v[i].warns ? t->text : t->text2, v[i].text, -1);
        ui_access(ui, comp_id(c, v[i].id), r, v[i].warns ? "status" : "label", v[i].text, NULL);
        if (!strcmp(v[i].id, "rough")) continue; // goes with the first change
        const char *off = arena_printf(&ui->frame, "%s-off", v[i].id);
        if (!ui_icon_button(ui, comp_id(c, off), (Rect){x + w - 28, r.y - 5, 28, 28}, IC_CLOSE, tr("Close"), BTN_SMALL)) continue;
        if (!strcmp(v[i].id, "secret")) c->note_off = hash_str(v[i].text);
        else if (!strcmp(v[i].id, "before")) c->said_before = false;
        else if (!strcmp(v[i].id, "unsent")) c->unsent = UNSENT_NOT, keep_write(c);
        else c->shut = SHUT_NOT;
    }
    return h;
}

enum { MO_TEMPLATES = 1, MO_HIGH, MO_NORMAL, MO_LOW, MO_RECEIPT, MO_REMIND, MO_KEYS, MO_FROM, MO_REPLY, MO_PLAIN, MO_DOCK, MO_CLOSE, MO_QUOTE };
static void more_menu(Composer *c, UI *ui, Rect at) {
    Id id = comp_id(c, "more");
    if (ui_icon_button(ui, comp_id(c, "more-button"), at, IC_MORE, tr("More"), ui_menu_is_open(ui, id) ? BTN_ON : 0)) ui_menu_open_rect(ui, id, at);
    if (!ui_menu_is_open(ui, id)) return;
    Draft *d = &c->d;
    MenuItem m[20];
    int n = 0;
    m[n++] = (MenuItem){.label = tr("Templates"), .icon = IC_TEMPLATE, .id = MO_TEMPLATES};
    m[n++] = (MenuItem){.label = tr("Remind me if nobody replies"), .icon = IC_BELL, .id = MO_REMIND, .checked = d->remind_at != 0};
    m[n++] = (MenuItem){.label = tr("Ask for a read receipt"), .icon = IC_READ, .id = MO_RECEIPT, .checked = d->ask_receipt};
    m[n++] = (MenuItem){.label = tr("Sign and encrypt"), .icon = IC_LOCK, .id = MO_KEYS, .checked = d->sign || d->encrypt};
    int urgent = n;
    m[n++] = (MenuItem){.label = tr("Importance"), .icon = IC_WARNING, .id = 99};
    m[n++] = (MenuItem){0};
    if (!c->show_from) m[n++] = (MenuItem){.label = tr("Choose the sender"), .icon = IC_PERSON, .id = MO_FROM};
    if (!c->f[FL_REPLY].shown) m[n++] = (MenuItem){.label = tr("Set a reply address"), .icon = IC_REPLY, .id = MO_REPLY};
    m[n++] = (MenuItem){.label = tr("Plain text"), .icon = IC_FILE_TEXT, .id = MO_PLAIN, .checked = d->plain};
    if (c->win) m[n++] = (MenuItem){.label = tr("Back into the main window"), .icon = IC_COLLAPSE, .id = MO_DOCK};
    int top = n;
    m[urgent].submenu = n;
    m[urgent].submenu_n = 3;
    m[n++] = (MenuItem){.label = tr("Important"), .id = MO_HIGH, .checked = d->priority > 0};
    m[n++] = (MenuItem){.label = tr("Normal"), .id = MO_NORMAL, .checked = d->priority == 0};
    m[n++] = (MenuItem){.label = tr("Not urgent"), .id = MO_LOW, .checked = d->priority < 0};
    int got = ui_menu(ui, id, m, top, false);
    switch (got) {
    case 0: return;
    case MO_TEMPLATES: c->tpl_naming = false; ui_popup_open(ui, comp_id(c, "templates"), at); if (template_count()) ui_focus(ui, comp_id(c, "tpl-search")); return;
    case MO_HIGH: d->priority = 1; break;
    case MO_NORMAL: d->priority = 0; break;
    case MO_LOW: d->priority = -1; break;
    case MO_RECEIPT: d->ask_receipt = !d->ask_receipt; break;
    case MO_REMIND: later_open(c, ui, at, true); return;
    case MO_KEYS: pgp_init(); ui_popup_open(ui, comp_id(c, "keys"), at); return;
    case MO_FROM: c->show_from = true; break;
    case MO_REPLY: c->f[FL_REPLY].shown = true; ui_focus(ui, comp_id(c, "reply")); break;
    case MO_PLAIN: if (d->plain) letter_plain(c, false); else if (letter_has_format(c)) c->plain_ask = true; else letter_plain(c, true); break;
    case MO_DOCK: loop_post(move_in, as_user(c)); return;
    }
    compose_touch(c);
}

static void foot_view(Composer *c, UI *ui, Rect r, float margin) {
    const Theme *t = ui->t;
    Rect in = inset(r, margin, 0);
    float cy = r.y + (r.h - 34) / 2;

    // Send, and beside it, on the same button, when
    const char *label = c->cert_waits ? tr("Checking the certificate") : c->wait_look ? tr("Checking") : c->wait_files ? tr("Waiting for files") : c->sealing ? c->d.encrypt ? tr("Encrypting") : c->d.sign ? tr("Signing") : tr("Loading the letter") : tr("Send");
    float w = ui_button_width(ui, IC_NONE, label, BTN_PRIMARY) + 4;
    Rect all = {in.x, cy, w + 30, 34}, send = {in.x, cy, w, 34}, later = {in.x + w, cy, 30, 34};
    Id sid = comp_id(c, "send"), lid = comp_id(c, "later");
    Hit hs = ui_hit(ui, sid, send), hl = ui_hit(ui, lid, later);
    dl_rect(ui->d, all, t->accent, 6);
    if (hs.hover || hs.held) dl_rect4(ui->d, send, with_alpha(0xFF17202C, hs.held ? .16f : .08f), (const float[4]){6, 0, 0, 6});
    if (hl.hover || hl.held || ui_menu_is_open(ui, comp_id(c, "later-menu"))) dl_rect4(ui->d, later, with_alpha(0xFF17202C, hl.held ? .16f : .08f), (const float[4]){0, 6, 6, 0});
    dl_rect(ui->d, (Rect){later.x, cy + 9, 1, 16}, with_alpha(t->on_accent, .22f), 0);
    ui_text(ui, send, T_BODY_BOLD, t->on_accent, 0, label);
    dl_icon(ui->d, IC_CHEVRON_DOWN, later.x + 7, cy + 9, 16, t->on_accent);
    if (ui_focus_visible(ui, sid)) ui_focus_ring(ui, send, 6);
    if (ui_focus_visible(ui, lid)) ui_focus_ring(ui, later, 6);
    ui_tooltip(ui, sid, send, tr("Send|ctrl+enter"));
    ui_tooltip(ui, lid, later, tr("Send later|ctrl+shift+enter"));
    ui_access(ui, sid, send, "button", label, NULL);
    ui_access(ui, lid, later, "button", tr("Send later"), NULL);
    if (hs.clicked) send_try(c, 0);
    if (hl.clicked) later_open(c, ui, all, false);

    // Things to put into the letter
    float x = all.x + all.w + 10, right = in.x + in.w;
    Rect b = {x, cy + 1, 32, 32};
#define NEXT b.x += 34
    if (ui_icon_button(ui, comp_id(c, "attach"), b, IC_ATTACH, tr("Attach files|ctrl+shift+a"), 0)) files_pick(c, false);
    NEXT;
    if (!c->d.plain) {
        if (ui_icon_button(ui, comp_id(c, "picture"), b, IC_IMAGE, tr("Picture in the text"), 0)) files_pick(c, true);
        NEXT;
        if (ui_icon_button(ui, comp_id(c, "link-button"), b, IC_LINK, tr("Link|ctrl+k"), 0)) link_open(c);
        NEXT;
    }
    Id emo = comp_id(c, "emoji");
    if (ui_icon_button(ui, comp_id(c, "emoji-button"), b, IC_EMOJI, tr("Emoji|ctrl+."), ui_popup_is_open(ui, emo) ? BTN_ON : 0)) emoji_open(ui, emo, b);
    NEXT;
    if (!c->d.plain) {
        if (ui_icon_button(ui, comp_id(c, "format-button"), b, IC_TEXT_SIZE, bar_shown(c) ? tr("Hide formatting") : tr("Formatting"), bar_shown(c) ? BTN_ON : 0)) bar_toggle(c);
        NEXT;
    }
#undef NEXT
    Rect trash = {right - 25, cy + 1, 32, 32}, more = {right - 59, cy + 1, 32, 32};
    if (ui_icon_button(ui, comp_id(c, "bin"), trash, IC_TRASH, tr("Throw away"), 0)) { throw_away(c); return; }
    more_menu(c, ui, more);
    // Saved: said quietly, and only when it is so
    Safety is = c->saved_once || c->dirty ? safety(c) : SAFE;
    const char *state = is == SAVING ? tr("Saving") : is == NOWHERE ? keep_trouble(c->num) : c->saved_once ? tr("Saved") : NULL, *whole = state;
    float room = more.x - b.x - 12;
    Rect at = {b.x, r.y, room, r.h};
    bool warns = is == NOWHERE;
#define FITS(s) (text_width_l(ui->d, ui_type(ui, T_SMALL), s, -1) <= room)
    if (c->d.encrypt && c->seal_unsure && keep_state(c->num) != KEEP_DONE) { // before "Not saved": coming back open is worse than coming back older
        whole = tr("The disk has not noted yet that Encrypt is on. If the computer goes off now, the letter may come back without it.");
        state = tr("Encrypt is not saved");
        ui_tooltip(ui, comp_id(c, "state"), at, whole);
        warns = true;
    } else if (is == NOWHERE) {
        if (!FITS(state)) state = tr("Not saved");
        ui_tooltip(ui, comp_id(c, "state"), at, whole);
    } else if (c->d.encrypt && open_left(c)) { // on this computer it is safe, but not yet from others
        whole = open_left(c);
        state = FITS(whole) ? whole : tr("Not secret yet");
        ui_tooltip(ui, comp_id(c, "state"), at, whole);
        ui_repaint_in(ui, .5f);
        warns = true;
    } else if (beside_there(c)) { // at the letter itself: several may have come back, and the message at the start says neither which one nor for how long
        whole = state = tr("A newer version of this letter is in Drafts.");
        ui_tooltip(ui, comp_id(c, "state"), at, whole);
        ui_repaint_in(ui, 1);
        warns = true;
    } else if (!c->d.encrypt && !c->dirty && c->saved_once && draft_trouble(&c->d)) { // on this disk, and the server will not have it, or not all of it
        whole = draft_trouble(&c->d);
        state = FITS(whole) ? whole : draft_safe(&c->d) ? tr("A file is missing") : tr("Not on the server yet");
        ui_tooltip(ui, comp_id(c, "state"), at, whole);
        ui_repaint_in(ui, 1);
        warns = true;
    } else if (is == SAFE && state && keep_bare(c->num) && !keep_reads(c->num) && (only_here(c) || !draft_safe(&c->d))) { // and the person may be about to tidy up
        whole = tr("A file has no copy. Leave it where it is until the letter is sent.");
        state = FITS(whole) ? whole : tr("A file has no copy");
        ui_tooltip(ui, comp_id(c, "state"), at, whole);
        warns = true;
    } else if (is == SAFE && state && only_here(c)) {
        whole = tr("Saved on this computer");
        state = FITS(whole) ? whole : tr("Saved here");
        if (c->d.encrypt) ui_tooltip(ui, comp_id(c, "state"), at, tr("Drafts of encrypted letters stay on this computer"));
    }
    const bool sign = warns && !FITS(state); // cut short it could say the opposite: "On the server..." is how "Not on the server yet" begins in Georgian
#undef FITS
    if (is != SAFE) ui_repaint_in(ui, .5f); // nobody tells when the server has it
    if (state && room > (sign ? 14 : 44)) {
        float a = ui_anim(ui, comp_id(c, "saved"), c->dirty ? .55f : 1, .2f);
        if (sign) dl_icon(ui->d, IC_WARNING, at.x + at.w - 16, at.y + (at.h - 16) / 2, 16, t->warn);
        else ui_text(ui, at, T_SMALL, warns ? t->warn : with_alpha(t->text2, a), 1, state);
        ui_access(ui, comp_id(c, "state"), at, "status", whole, NULL);
        if (!warns) ui_access_quiet(ui, comp_id(c, "state"));
    }
}

static float copy_width(UI *ui, int field) { return ceilf(text_width_l(ui->d, ui_type(ui, T_BODY), field == FL_CC ? tr("Cc") : tr("Bcc"), -1)) + 16; }
// Everything that scrolls: who it goes to, the subject, the text, what is quoted
static void paper_view(Composer *c, UI *ui, Rect view, const Look *k) {
    const Theme *t = ui->t;
    float x = view.x + k->margin, w = view.w - 2 * k->margin, field_w = w - k->stamp_w - 28;
    bool wide = field_w > 220;
    if (!wide) field_w = w;
    Id sid = comp_id(c, "paper");
    EditOpt opt = {.placeholder = tr("Write your letter"), .type = T_READ, .line_height = 1.55f, .late_elsewhere = true}, side = {.type = T_READ, .line_height = 1.55f, .color = t->text2, .late_elsewhere = true};

    // A press takes the focus away for a moment; only another part of the letter ends the work on the addresses
    static const char *const lines[] = {"to", "cc", "bcc", "reply"}, *const others[] = {"subject", "letter", "signature", "quote"};
    for (int i = 0; i < 4; i++) {
        if (ui_has_focus(ui, comp_id(c, lines[i]))) c->addressing = true;
        if (ui_has_focus(ui, comp_id(c, others[i]))) c->addressing = false;
    }

    advice_ask(c);

    // Heights first
    bool moving = ui_dragging(ui, "recipient"), show[FL_N];
    static const int order[] = {FL_TO, FL_CC, FL_BCC, FL_REPLY};
    float head = 0, fh[FL_N] = {0}, copies = 10 + copy_width(ui, FL_CC) + copy_width(ui, FL_BCC); // at the end of the first line; for both, or names would jump when one goes
    const bool some = !c->f[FL_CC].shown || !c->f[FL_BCC].shown, own_row = some && field_w - copies - label_width(c, ui) < 120; // whom it goes to is read first: then they stand below
    for (int i = 0; i < FL_N; i++) {
        int f = order[i];
        show[f] = c->f[f].shown || (moving && f != FL_REPLY);
        // The first line shares its row with the ways to open the others
        float fw = f == FL_TO && some && !own_row ? field_w - copies : field_w;
        if (show[f]) head += fh[f] = field_view(c, ui, f, (Rect){x, 0, fw, 0}, false);
    }
    if (own_row) head += 32;
    if (c->show_from) head += 32;
    float subject_y = head + 8, chips = options_view(c, ui, x, 0, w, false), options = chips + notes_view(c, ui, x, 0, w, false);
    head = MAX(subject_y + 36, wide ? k->stamp_h + 4 : 0) + options + 14;
    float body = MAX(editor_height(ui, c->ed, w, opt), 96), sig = 0, quote = 0;
    bool has_sig = !editor_empty(c->sig) || ui_has_focus(ui, comp_id(c, "signature"));
    if (has_sig) sig = editor_height(ui, c->sig, w, side) + 20;
    float in = c->redirect ? 0 : 16;
    if (c->redirect) body = editor_empty(c->ed) ? 0 : editor_height(ui, c->ed, w, opt), opt.placeholder = NULL;
    EditOpt old = c->redirect ? opt : side;
    if (!c->quote_gone) quote = c->redirect ? editor_height(ui, c->quote, w, old) + 8 : c->quote_open ? editor_height(ui, c->quote, w - in, old) + 52 : 44;
    float total = head + body + sig + quote + 20;

    Scroll sc = ui_scroll_begin(ui, sid, view, total);
    float top = view.y - *sc.offset, y = top;

    // The empty paper under the text belongs to it
    Id rest = comp_id(c, "rest");
    Rect below = {view.x, top + head, view.w, MAX(total - head, view.h - head)};
    if (ui_hit(ui, rest, below).pressed) {
        Buf b = {0};
        editor_text(c->ed, &b);
        ui_focus(ui, comp_id(c, "letter"));
        if (ui->my > top + head + body) editor_select(c->ed, (int)b.n, (int)b.n);
        buf_free(&b);
    }
    if (ui_hover(ui, rest, below)) ui_cursor(ui, CUR_TEXT);

    if (wide) recipient_stamp(c, ui, (Rect){x + w - k->stamp_w, top + 4, k->stamp_w, k->stamp_h});
    for (int i = 0; i < FL_N; i++) {
        int f = order[i];
        if (!show[f]) continue;
        float fw = field_w;
        if (f == FL_TO && some) {
            if (!own_row) fw -= copies;
            float lx = x + field_w, ly = y + 2;
            if (own_row) { // under the names
                lx = x + label_width(c, ui) - 8, ly += fh[f];
                for (int j = FL_CC; j <= FL_BCC; j++) if (!c->f[j].shown) lx += copy_width(ui, j);
            }
            for (int j = FL_BCC; j >= FL_CC; j--) {
                if (c->f[j].shown) continue;
                const char *name = j == FL_CC ? "Cc" : "Bcc";
                float bw = copy_width(ui, j);
                lx -= bw;
                Rect b = {lx, ly, bw, 28};
                Id id = comp_id(c, j == FL_CC ? "show-cc" : "show-bcc");
                Hit h = ui_hit(ui, id, b);
                if (h.hover) dl_rect(ui->d, b, t->hover, 6);
                if (ui_focus_visible(ui, id)) ui_focus_ring(ui, b, 6);
                ui_text(ui, b, T_BODY, h.hover ? t->text : t->text2, 0, tr(name));
                ui_tooltip(ui, id, b, j == FL_CC ? tr("Copy to others|ctrl+shift+c") : tr("Copy that nobody else sees|ctrl+shift+b"));
                ui_access(ui, id, b, "button", arena_printf(&ui->frame, "%s %s", tr("Add"), tr(name)), NULL);
                if (h.clicked) { c->f[j].shown = true; ui_focus(ui, comp_id(c, j == FL_CC ? "cc" : "bcc")); ui_repaint(ui); }
            }
        }
        field_view(c, ui, f, (Rect){x, y, fw, fh[f]}, true);
        y += fh[f] + (own_row && f == FL_TO ? 32 : 0);
    }
    if (c->show_from) { from_view(c, ui, (Rect){x, y, field_w, 32}); y += 32; }

    y = top + subject_y;
    Id subject = comp_id(c, "subject");
    int got = ui_field(ui, subject, (Rect){x, y, field_w, 36}, &c->subject, (FieldOpt){.placeholder = tr("Subject"), .borderless = true, .type = T_TITLE});
    if (got & FIELD_ENTER) c->focus_next = 3;
    if (got & FIELD_ESC) c->esc = true;
    y = top + head - options - 14;
    if (chips > 0) options_view(c, ui, x, y, w, true);
    notes_view(c, ui, x, y + chips, w, true);

    // The letter
    y = top + head;
    Id letter = comp_id(c, "letter");
    c->body = (Rect){x, y, w, body};
    bool changed = false;
    if (compose_front(c) && c->sent_at <= 0) {
        if (ui_has_focus(ui, letter)) { complete_view(c, ui); c->last = c->ed; }
        format_keys(c, ui);
        if (ui_has_focus(ui, letter) || ui_has_focus(ui, comp_id(c, "signature")) || ui_has_focus(ui, comp_id(c, "quote"))) files_paste(c, ui);
    }
    int was[2], is[2], n_ev;
    editor_selection(c->ed, &was[0], &was[1]);
    const Event *ev = ui_events(ui, &n_ev);
    bool down = false, here = ui_has_focus(ui, letter);
    for (int i = 0; i < n_ev; i++) down |= ev[i].type == EV_KEY && ev[i].key == KEY_DOWN && !ev[i].mods;
    editor_view(ui, letter, c->ed, c->body, opt, &changed);
    ui_access(ui, letter, c->body, "text", tr("Letter"), NULL);
    // Text, Tab, Enter sends. The signature is there for the mouse, for the arrow down from the last line, and for Shift+Tab from Send
    if (here && ui_key(ui, KEY_TAB, 0)) ui_focus(ui, comp_id(c, "send"));
    editor_selection(c->ed, &is[0], &is[1]);
    if (here && down && has_sig && c->completing == CMP_NONE && was[0] == is[0] && was[1] == is[1] && is[0] == is[1]) {
        Buf words = {0};
        editor_text(c->ed, &words);
        if (is[0] == (int)words.n) { editor_select(c->sig, 0, 0); ui_focus(ui, comp_id(c, "signature")); ui_repaint(ui); }
        buf_free(&words);
    }
    spell_menu(c, ui, c->ed, letter, c->body);
    y += body;
    if (has_sig) {
        Id id = comp_id(c, "signature");
        Rect r = {x, y + 20, w, sig - 20};
        bool ch = false;
        if (ui_has_focus(ui, id)) c->last = c->sig;
        editor_view(ui, id, c->sig, r, side, &ch);
        ui_access(ui, id, r, "text", tr("Signature"), NULL);
        spell_menu(c, ui, c->sig, id, r);
        changed |= ch;
        y += sig;
    }
    bool folds = !c->quote_gone && !c->redirect;
    if (folds) {
        Rect b = {x, y + 16, 40, 20};
        Id id = comp_id(c, "fold");
        Hit h = ui_hit(ui, id, b);
        dl_rect(ui->d, b, h.hover ? t->press : t->hover, 6);
        if (ui_focus_visible(ui, id)) ui_focus_ring(ui, b, 6);
        for (int i = 0; i < 3; i++) dl_circle(ui->d, b.x + 13 + (float)i * 7, b.y + 10, 1.6f, t->text2);
        const char *tip = c->quote_open ? tr("Fold the quoted text") : tr("Show the quoted text");
        ui_tooltip(ui, id, b, tip);
        ui_access(ui, id, b, "button", tip, NULL);
        if (h.clicked) { if (c->quote_open) c->quote_open = false; else letter_unfold(c); }
        if (c->quote_open) {
            Rect x_ = {x + 44, y + 12, 28, 28};
            if (ui_icon_button(ui, comp_id(c, "quote-off"), x_, IC_CLOSE, tr("Leave the quoted text out"), BTN_SMALL)) {
                letter_unquoted(c);
                compose_touch(c);
            }
            dl_rect(ui->d, (Rect){x, y + 48, 2, quote - 52}, with_alpha(t->text, .18f), 1);
        }
    }
    if (!c->quote_gone && c->quote_open) {
        Id q = comp_id(c, "quote");
        Rect r = c->redirect ? (Rect){x, y, w, quote - 8} : (Rect){x + in, y + 48, w - in, quote - 52};
        bool ch = false;
        if (ui_has_focus(ui, q)) c->last = c->quote;
        editor_view(ui, q, c->quote, r, old, &ch);
        ui_access(ui, q, r, "text", tr("Quoted text"), NULL);
        spell_menu(c, ui, c->quote, q, r);
        changed |= ch;
    }

    // The caret stays in view, whatever moved it
    Editor *e = active_editor(c);
    int from, to;
    editor_selection(e, &from, &to);
    bool in_text = ui_has_focus(ui, letter) || ui_has_focus(ui, comp_id(c, "signature")) || ui_has_focus(ui, comp_id(c, "quote"));
    if (in_text && (changed || c->scroll_caret || from != c->caret_seen[0] || to != c->caret_seen[1])) {
        Rect caret = {0};
        editor_word_before(e, NULL, 0, &caret);
        if (caret.h > 0) ui_scroll_to(ui, sid, caret.y - top - 12, caret.h + 28);
        c->scroll_caret = false;
    }
    c->caret_seen[0] = from, c->caret_seen[1] = to;
    if (changed) files_from_text(c), ui_repaint(ui); // the lists under the caret look at the text once more
    ui_scroll_end(ui, &sc);
    if (*sc.offset > 1) dl_rect(ui->d, (Rect){view.x, view.y, view.w, 1}, t->line, 0);
}

// What needs the words waits until the fields have drawn: in a slow frame the last of them come together with the key
typedef enum { KEY_NOTHING, KEY_SEND, KEY_LATER_, KEY_LINK } SheetKey;
static SheetKey keys_of_sheet(Composer *c, UI *ui) {
    SheetKey what = KEY_NOTHING;
    if (ui_key(ui, KEY_ENTER, MOD_CTRL)) what = KEY_SEND;
    if (ui_key(ui, KEY_ENTER, MOD_CTRL | MOD_SHIFT)) what = KEY_LATER_;
    if (ui_key(ui, 'a', MOD_CTRL | MOD_SHIFT)) files_pick(c, false);
    if (ui_key(ui, '.', MOD_CTRL)) emoji_open(ui, comp_id(c, "emoji"), (Rect){c->sheet.x + 24, c->sheet.y + c->sheet.h - 46, 100, 34});
    // From the lines for people and the subject nothing happens, not even the search of the window behind
    bool in_text = ui_has_focus(ui, comp_id(c, "letter")) || ui_has_focus(ui, comp_id(c, "signature")) || ui_has_focus(ui, comp_id(c, "quote"));
    if (ui_key(ui, 'k', MOD_CTRL) && in_text) what = KEY_LINK;
    for (int i = 0; i < 2; i++) if (ui_key(ui, i ? 'b' : 'c', MOD_CTRL | MOD_SHIFT)) {
        c->f[i ? FL_BCC : FL_CC].shown = true;
        ui_focus(ui, comp_id(c, i ? "bcc" : "cc"));
    }
    return what;
}

static void sheet_view(Composer *c, UI *ui, Rect r, const Look *k) {
    const Theme *t = ui->t;
    c->sheet = r;
    c->esc = false;
    not_held(ui);
    SheetKey key = KEY_NOTHING;
    if (!account_get(c->d.account) && account_count()) { // written before the first account was there
        compose_sender(c, account_of_sender(c->d.from), NULL); // or its account was removed: it does not go out as somebody else (920)
        c->show_from |= account_at(0)->identities.n > 1 || account_count() > 1;
    }
    if (compose_front(c) && !c->checking && !c->asking && !c->seal_ask && c->sent_at <= 0) key = keys_of_sheet(c, ui);
    Rect in = r;
    if (k->strip) strip_view(c, ui, cut_top(&in, STRIP), k->margin);
    else cut_top(&in, 16);
    Rect foot = cut_bottom(&in, FOOT);
    if (bar_shown(c)) {
        Rect bar = cut_bottom(&in, FORMAT);
        dl_rect(ui->d, (Rect){r.x, bar.y, r.w, 1}, t->line, 0);
        format_view(c, ui, (Rect){r.x + k->margin - 10, bar.y + 6, r.w - 2 * k->margin + 14, 32});
    }
    float files = files_height(c, r.w - 2 * k->margin);
    if (files > 0) {
        Rect strip = cut_bottom(&in, files + 8);
        files_view(c, ui, (Rect){r.x + k->margin, strip.y + 8, r.w - 2 * k->margin, files});
    }
    paper_view(c, ui, in, k);
    editor_late_foot(ui, comp_id(c, "loading"), (Editor *[]){c->ed, c->sig, c->quote}, 3, (Rect){in.x + k->margin, in.y, in.w - 2 * k->margin, in.h});
    if (key == KEY_SEND) send_try(c, 0);
    if (key == KEY_LATER_) later_open(c, ui, (Rect){r.x + 24, r.y + r.h - 46, 100, 34}, false);
    if (key == KEY_LINK) link_open(c);
    foot_view(c, ui, foot, k->margin);
    if (c->dead) return;

    // What opens over it
    link_view(c, ui);
    table_view(c, ui);
    templates_view(c, ui);
    keys_view(c, ui);
    later_view(c, ui);
    waiting_view(ui);
    char emo[64];
    bool more = false;
    if (emoji_picker(ui, comp_id(c, "emoji"), emo, &more)) {
        editor_insert_text(active_editor(c), emo, (int)strlen(emo));
        if (!more) c->focus_next = 3;
        compose_touch(c);
    }
    files_drop(c, ui, r);
    int say = ui_confirm(ui, comp_id(c, "plain-ask"), &c->plain_ask, tr("Switch to plain text?"),
                         tr("Bold words, colours, pictures and tables will be lost. If you switch back without changing anything, they return."), tr("Use plain text"), false);
    if (say == 1) letter_plain(c, true);
    leaving_view(c, ui);
    if (c->dead) return;
    send_run(c, ui);
    if (c->dead) return;

    if (c->focus_next && !compose_front(c)) c->focus_next = 0; // the keyboard is another one's
    if (c->focus_next && !c->checking && !c->asking) {
        const Editor *e = active_editor(c);
        const char *text = e == c->sig ? "signature" : e == c->quote ? "quote" : "letter";
        ui_focus(ui, comp_id(c, c->focus_next == 1 ? "to" : c->focus_next == 2 ? "subject" : text));
        c->focus_next = 0;
        ui_repaint(ui);
    }
    if (compose_front(c) && c->sent_at <= 0 && !c->checking && !c->asking && (c->esc || ui_key(ui, KEY_ESC, 0))) {
        close_letter(c);
        return;
    }
    watch(c);
}
static void leaving_begin(Composer *c, UI *ui, float *lift) { // once stamped, the letter lifts off
    float t = c->sent_at > 0 && !ui->reduce_motion ? CLAMP((float)((ui->now - c->sent_at - .26) / .16), 0, 1) : 0;
    *lift = t;
    dl_push_alpha(ui->d, 1 - t);
    dl_push_offset(ui->d, 0, -28 * ui_ease(t));
}
static void leaving_end(UI *ui) { dl_pop_offset(ui->d); dl_pop_alpha(ui->d); }

static void draw_window(Composer *c) {
    UI *ui = c->ui;
    ui->reduce_motion = cfg.reduce_motion;
    ui->text_scale = cfg.text_scale > 0 ? cfg.text_scale : 1;
    ui_begin(ui);
    c->lock_shown = app.locked;
    win_set_title(c->win, app.locked ? APP_NAME : title_of(c));
    if (app.locked) {
        dl_rect(ui->d, rect(0, 0, ui->w, ui->h), ui->t->ink, 0);
        ui_empty(ui, rect(0, 0, ui->w, ui->h), IC_LOCK, tr("Fosta is locked"), tr("Unlock it in the main window."));
        ui_end(ui);
        win_present(c->win, ui->d);
        return;
    }
    ui_push_id(ui, comp_id(c, "window"));
    dl_rect(ui->d, rect(0, 0, ui->w, ui->h), ui->t->sheet, 0);
    // Lines stay readable however wide the window is
    float margin = ui->w < 480 ? 16 : MAX(28, (ui->w - 720) / 2), lift;
    Look k = {margin, 60, 72, 0, !win_decorated(c->win)};
    leaving_begin(c, ui, &lift);
    sheet_view(c, ui, rect(0, 0, ui->w, ui->h), &k);
    leaving_end(ui);
    ui_pop_id(ui);
    ui_end(ui);
    win_present(c->win, ui->d);
}

// ── Going away ──────────────────────────────────────────────────
// A sheet is drawn into a list of its own. When it closes or is put aside, that last picture of it fades
typedef struct { DrawList *d; double since; } Fading;
static Vec(Fading) fading;
static void fading_end(void) {
    for (int i = 0; i < fading.n; i++) dl_free(fading.v[i].d);
    vec_free(&fading);
}
static DrawList *sheet_begin(UI *ui) {
    DrawList *under = ui->d, *own = dl_new();
    dl_begin(own, ui->w, ui->h, dl_scale(under));
    ui->d = own;
    return under;
}
static void sheet_end(Composer *c, UI *ui, DrawList *under, bool was_sent) {
    DrawList *own = ui->d;
    ui->d = under;
    if ((c->dead || c->place == PLACE_TAB) && !was_sent && !ui->reduce_motion && dl_own_images(own, 1 << 21)) {
        vec_push(&fading, ((Fading){own, ui->now}));
        dl_append(under, own); // this frame still shows all of it
        ui_repaint(ui);
        return;
    }
    dl_append(under, own);
    dl_free(own);
}
static void fading_view(UI *ui) {
    for (int i = fading.n - 1; i >= 0; i--) {
        float t = (float)((ui->now - fading.v[i].since) / .12);
        if (t < 1 && !ui->reduce_motion && dl_scale(fading.v[i].d) == dl_scale(ui->d)) {
            dl_append_alpha(ui->d, fading.v[i].d, 1 - ui_ease(t));
            ui_repaint(ui);
            continue;
        }
        dl_free(fading.v[i].d);
        vec_del(&fading, i);
    }
    if (!fading.n) vec_free(&fading);
}

// ── Docked ──────────────────────────────────────────────────────
static void tab_view(Composer *c, UI *ui, Rect r) {
    const Theme *t = ui->t;
    Id id = comp_id(c, "tab");
    Hit h = ui_hit(ui, id, (Rect){r.x, r.y, r.w, r.h});
    float up = ui_anim(ui, id, h.hover ? 4 : 0, .12f); // a letter in a rack, pulled up a little
    r.y -= up, r.h += up;
    dl_shadow(ui->d, r, 10, 18, 2, t->shadow);
    dl_rect4(ui->d, r, t->sheet, (const float[4]){10, 10, 0, 0});
    const Addr *who = c->d.to.n ? &c->d.to.v[0] : NULL;
    float x = r.x + 14;
    if (who) {
        char letters[12];
        addr_letters(who, letters);
        dl_stamp(ui->d, (Rect){x, r.y + 9, 19, 23}, who->email, letters, 0, 0, contact_photo(who->email), t->dark);
        x += 28;
    }
    Rect close = {r.x + r.w - 34, r.y + 6, 28, 28};
    bool aside = only_here(c) && !links_wait(c); // closing has put it here
    if (c->hushed) { // it has something to ask
        dl_icon(ui->d, IC_WARNING, x, r.y + (STRIP - 16) / 2, 16, t->warn);
        x += 22;
    }
    ui_text(ui, (Rect){x, r.y, close.x - x - 4, STRIP}, T_BODY_MED, t->text, -1, title_of(c));
    if (ui_focus_visible(ui, id)) ui_focus_ring(ui, r, 10);
    ui_access(ui, id, r, "tab", title_of(c), c->hushed ? speaks_of(c) : NULL);
    if (ui_icon_button(ui, comp_id(c, "tab-close"), close, IC_CLOSE, aside ? tr("Throw away") : tr("Close and keep the draft"), BTN_SMALL)) {
        if (aside) throw_away(c);
        else close_letter(c);
        return;
    }
    if (h.clicked) {
        if (c->place == PLACE_TAB) c->place = c->back == PLACE_TAB ? PLACE_DOCK : c->back;
        front = c;
        c->hushed = 0;
        c->used = ui->now;
        c->focus_next = 3;
        ui_repaint(ui);
    }
    watch(c);
}

static void look_for_front(UI *ui) {
    int n;
    const Event *e = ui_events(ui, &n);
    for (int i = 0; i < n; i++) {
        if (e[i].type != EV_BUTTON || !e[i].down) continue;
        Composer *hit = NULL;
        for (int k = 0; k < app.composers.n; k++) {
            Composer *c = app.composers.v[k];
            if (!c->dead && !c->win && !c->under && c->place != PLACE_TAB && !c->squeezed && inside(c->sheet, e[i].x, e[i].y) && (!hit || c->place == PLACE_LARGE)) hit = c;
        }
        if (hit) hit->used = ui->now;
        front = hit;
    }
}

void compose_views(Rect area) {
    UI *ui = app.ui;
    static bool restored;
    if (!restored) { restored = true; keep_restore(); }
    if (!ui) return;
    undo_key(ui);
    fading_view(ui);
    post_view(ui);

    Composer *v[64];
    int n = 0;
    for (int i = 0; i < app.composers.n && n < COUNT(v); i++) {
        Composer *c = app.composers.v[i];
        if (c->dead || c->win) continue;
        if (c->under) { watch(c); continue; }
        c->ui = ui;
        v[n++] = c;
    }
    if (!n) return;
    look_for_front(ui);
    const Theme *t = ui->t;
    bool narrow = area.w < 640;

    // Who has room: the one in front always, then those used last
    Composer *large = NULL;
    for (int i = 0; i < n; i++) {
        v[i]->squeezed = false;
        if (v[i]->place == PLACE_LARGE || (narrow && v[i]->place == PLACE_DOCK)) {
            if (!large || v[i] == front || (large != front && v[i]->used > large->used)) large = v[i];
        }
    }
    for (int i = 0; i < n; i++) if (v[i] != large && (v[i]->place == PLACE_LARGE || (narrow && v[i]->place == PLACE_DOCK))) v[i]->squeezed = true;
    float avail = area.w - 2 * MARGIN, tab = TAB_W;
    for (;;) {
        float need = 0;
        Composer *oldest = NULL;
        int open = 0;
        for (int i = 0; i < n; i++) {
            if (v[i] == large) continue;
            bool folded = v[i]->place == PLACE_TAB || v[i]->squeezed;
            need += (folded ? TAB_W : DOCK_W) + 12;
            if (folded) continue;
            open++;
            if (v[i] != front && (!oldest || v[i]->used < oldest->used)) oldest = v[i];
        }
        if (need - 12 <= avail) break;
        if (oldest && open > 1) { oldest->squeezed = true; continue; }
        int tabs = 0;
        for (int i = 0; i < n; i++) tabs += v[i] != large && (v[i]->place == PLACE_TAB || v[i]->squeezed);
        if (tabs) tab = MAX(96, (avail - (open ? MIN(DOCK_W, avail) + 12 : 0)) / (float)tabs - 12);
        break;
    }

    float x = area.x + area.w - MARGIN, bottom = area.y + area.h, lift;
    for (int k = 0; k < 2 * n; k++) { // open sheets stand on the right, the folded ones beside them
        Composer *c = v[k % n];
        bool folded = c->place == PLACE_TAB || c->squeezed;
        if (c == large || folded != (k >= n)) continue;
        float w = folded ? tab : MIN(DOCK_W, avail);
        x -= w;
        float gx = ui_anim(ui, comp_id(c, "x"), x, .16f);
        ui_push_id(ui, comp_id(c, "sheet"));
        if (folded) {
            if (!narrow || !large) tab_view(c, ui, (Rect){gx, bottom - STRIP, w, STRIP});
        } else {
            float h = MIN(DOCK_H, area.h - 12);
            Rect r = {gx, bottom - h, w, h};
            // It rises from the edge when it opens
            float *born = ui_state(ui, comp_id(c, "born"), sizeof(float));
            if (!*born) *born = (float)(ui->now - floor(ui->now / 1e5) * 1e5) + 1;
            float age = (float)(ui->now - floor(ui->now / 1e5) * 1e5) + 1 - *born, rise = ui->reduce_motion ? 1 : ui_ease(age / .18f);
            if (rise < 1) ui_repaint(ui);
            r.y += roundf((1 - rise) * 36);
            bool sent = c->sent_at > 0;
            DrawList *under = sheet_begin(ui);
            leaving_begin(c, ui, &lift);
            dl_push_alpha(ui->d, .3f + .7f * rise);
            dl_shadow(ui->d, r, 10, 32, 6, t->shadow);
            dl_rect4(ui->d, r, t->sheet, (const float[4]){10, 10, 0, 0});
            ui_cover(ui, comp_id(c, "ground"), r);
            Look look = {24, 52, 62, 10, true};
            sheet_view(c, ui, r, &look);
            dl_pop_alpha(ui->d);
            leaving_end(ui);
            sheet_end(c, ui, under, sent);
        }
        ui_pop_id(ui);
        x -= 12;
    }
    if (!large && x - area.x > 320) ui_toast_area(ui, (Rect){area.x, area.y, x - area.x, area.h});
    if (!large || large->dead) return;
    Composer *c = large;
    ui_push_id(ui, comp_id(c, "sheet"));
    if (narrow) { // the sheet is all there is
        leaving_begin(c, ui, &lift);
        dl_rect(ui->d, area, t->sheet, 0);
        ui_cover(ui, comp_id(c, "ground"), area);
        Look k = {area.w < 480 ? 16 : 24, 52, 62, 0, true};
        sheet_view(c, ui, area, &k);
        leaving_end(ui);
    } else {
        float dim = ui_anim(ui, comp_id(c, "dim"), 1, .16f);
        dl_rect(ui->d, area, with_alpha(t->dark ? 0xFF0B1017 : 0xFF17202C, (t->dark ? .55f : .32f) * dim), 0);
        Id id = comp_id(c, "scrim");
        if (ui_cover(ui, id, area).clicked) { c->place = PLACE_DOCK; ui_repaint(ui); }
        float w = MIN(LARGE_W, area.w - 48), h = area.h - 56;
        Rect r = {area.x + roundf((area.w - w) / 2), area.y + 28, w, h};
        bool sent = c->sent_at > 0;
        DrawList *under = sheet_begin(ui);
        leaving_begin(c, ui, &lift);
        dl_shadow(ui->d, r, 10, 48, 12, t->shadow);
        dl_rect(ui->d, r, t->sheet, 10);
        ui_cover(ui, comp_id(c, "ground"), r);
        Look k = {40, 60, 72, 10, true};
        sheet_view(c, ui, r, &k);
        leaving_end(ui);
        sheet_end(c, ui, under, sent);
    }
    ui_pop_id(ui);
}
