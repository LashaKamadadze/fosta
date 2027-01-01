// Letting others see a mailbox, a calendar or an address book, or change it. Nothing of it is kept here: the
// list is the server's, and what is about to happen is said before it does.
#include "app/calendar.h"
#include "app/shell.h"
#include "sys/a11y.h"
#include <math.h>

typedef struct { Principal *who; int may; bool me; } Person;
static struct {
    bool open, started;
    ShareKind kind;
    int id;
    int serial;             // of the last question: older answers find nobody
    bool waiting;           // for its answer
    bool adding;            // it was the one from the field
    bool known;             // the list is here
    bool reread;            // and older than a change that is over now
    bool again;             // somebody wants it read once more, and there was no connection: as soon as there is one
    char *trouble;
    Vec(Person) with;
    Buf who;
    int row, may;           // of the list below the field; what the next one may do
    int most;               // that can be given: of what is somebody else's not more than we have
    // Asked before it is done to somebody who is on the list already, or whose own address is another one than was written. Whoever was shown gets it, and nobody else
    bool asking;
    Principal *whom;
    Vec(Principal *) meant; // several may be: one of them is to be chosen
    char *written;          // what was written in the field; NULL: it is about somebody on the list
    int then;
    bool renames;           // SHARE_ALL includes that
    bool stuck;             // we may not share it any more
} sh;

static void forget(void) {
    for (int i = 0; i < sh.with.n; i++) principal_drop(sh.with.v[i].who);
    sh.with.n = 0;
}
static const char *right_name(int may);
static char *copy(const char *s) { return s ? xstrdup(s) : NULL; }
static void ask_about(const Principal *who, int then);
// Changes that are still on their way, also those whose dialog was closed meanwhile: until they are over a list of the same thing may be older than they are
typedef struct { ShareKind kind; int id, serial; } Given;
static Vec(Given) given;
static bool gives_here(void) { for (int i = 0; i < given.n; i++) if (given.v[i].kind == sh.kind && given.v[i].id == sh.id) return true; return false; }
static void told(const Shares *s, const char *err, void *user) {
    if ((int)(intptr_t)user != sh.serial) return;
    if (gives_here()) return; // `changed` asks anew when that is over
    sh.waiting = false;
    free(sh.trouble);
    sh.trouble = copy(err);
    if (s && s->unsure) forget(), sh.known = false; // what stood there was true before: nobody is shown, nor can be clicked, until it is read anew
    else if (s) {
        forget();
        for (int i = 0; i < s->n; i++) vec_push(&sh.with, ((Person){principal_hold(s->v[i].who), CLAMP(s->v[i].may, SHARE_BUSY, SHARE_OTHER), s->v[i].me}));
        sh.renames = s->renames, sh.stuck = s->stuck;
        sh.most = CLAMP(s->most, SHARE_READ, SHARE_ALL);
        sh.may = MIN(sh.may, sh.most);
        sh.known = true;
        for (int i = 0; i < sh.with.n && sh.adding && !err && app.ui; i++) { // he stands in the list now, and nothing else tells it to who cannot see that
            const Person *p = &sh.with.v[i];
            if (principal_same(p->who, sh.whom)) a11y_say(arena_printf(&app.ui->frame, "%s: %s", person_name(principal_address(p->who), principal_name(p->who)), right_name(p->may)), false);
        }
        if (sh.adding && !err) cal_set_text(&sh.who, ""), sh.may = SHARE_READ; // the next one begins with little again
    }
    if (app.ui) ui_repaint(app.ui);
}
// A change that is refused after the dialog was closed must not pass for done
static void changed(const Shares *s, const char *err, void *user) {
    const int serial = (int)(intptr_t)user;
    bool here = false; // the same thing stands in the dialog, opened anew
    for (int i = 0; i < given.n; i++) if (given.v[i].serial == serial) { here = given.v[i].kind == sh.kind && given.v[i].id == sh.id; vec_del(&given, i); break; }
    if (err && serial != sh.serial && app.ui) ui_toast(app.ui, err, NULL, NULL, NULL);
    told(s, err, user);
    if (serial != sh.serial && here && sh.open && !gives_here()) {
        sh.reread = true;
        if (app.ui) ui_repaint(app.ui);
    }
}
static bool fixed(void) { return (sh.waiting && sh.adding) || sh.asking; } // an answer, or a question, is about what stands there
static void *ask_next(bool adding) {
    sh.waiting = true;
    sh.adding = adding;
    free(sh.trouble);
    sh.trouble = NULL;
    return (void *)(intptr_t)++sh.serial;
}
static void give(const Principal *who, int may, bool adding) {
    void *no = ask_next(adding);
    vec_push(&given, ((Given){sh.kind, sh.id, sh.serial}));
    share_give(sh.kind, sh.id, who, may, changed, no);
}
// From the field: first who that may be. Whoever gets something for the first time is always shown before, and it is given to that very one
typedef struct { ShareKind kind; int id, may, serial; char *address; } Order;
static void found(const Shares *s, const char *err, void *user) {
    Order *o = user;
    const bool any = s && s->found && s->n, here = o->serial == sh.serial;
    if (any && here) {
        sh.waiting = false;
        ask_about(s->v[0].who, o->may);
        sh.written = xstrdup(o->address);
        for (int i = 0; i < s->n; i++) vec_push(&sh.meant, principal_hold(s->v[i].who));
        if (app.ui) ui_repaint(app.ui);
    } else changed(NULL, any ? tr("Nothing was shared: it was not confirmed who is meant.") : err, (void *)(intptr_t)o->serial);
    free(o->address);
    free(o);
}
void share_open(ShareKind kind, int id) {
    if (!may_share(kind, id)) return;
    sh.open = true;
    sh.started = sh.known = sh.asking = sh.reread = sh.again = false;
    sh.kind = kind;
    sh.id = id;
    sh.may = SHARE_READ;
    sh.most = SHARE_ALL;
    sh.row = -1;
    cal_set_text(&sh.who, "");
    forget();
    share_list(kind, id, told, ask_next(false));
    if (app.ui) ui_repaint(app.ui);
}

// ── In words ────────────────────────────────────────────────────
static const char *right_name(int may) {
    static const char *const NAMES[] = {[SHARE_BUSY] = "Can see when you are busy", [SHARE_READ] = "Can read", [SHARE_WRITE] = "Can read and change", [SHARE_ALL] = "Can read, change and share", [SHARE_OTHER] = "Other rights"};
    return tr(NAMES[may]);
}
static const char *own_right(int may) { // ours, in what somebody else shares with us
    static const char *const NAMES[] = {[SHARE_BUSY] = "You can see when they are busy", [SHARE_READ] = "You can read", [SHARE_WRITE] = "You can read and change", [SHARE_ALL] = "You can read, change and share", [SHARE_OTHER] = "Other rights"};
    return tr(NAMES[may]);
}
static const Account *account(void) { // where it lies
    const Mailbox *b = sh.kind == SHARE_BOX ? box_get(sh.id) : NULL;
    const Calendar *c = sh.kind == SHARE_CALENDAR ? cal_get(sh.id) : NULL;
    const AddressBook *k = sh.kind == SHARE_BOOK ? book_get(sh.id) : NULL;
    return account_get(b ? b->account : c ? c->account : k ? k->account : 0);
}
static const Account *owner(void) { const Account *a = account(); return a && a->parent ? a : NULL; } // of what somebody else shares with us, and lets us share on; NULL: it is ours
static bool online(void) { const Account *a = account(); return a && a->state == ACC_OK; }
enum { NAMES_MAX = SHARE_OTHER + 1 };
typedef struct { const char *name[NAMES_MAX]; int may[NAMES_MAX], n, at; } Choices;
static Choices choices(int now) { // now: what somebody has. What cannot be given, or not by us, stands there only for whoever has it
    Choices c = {0};
    const int least = sh.kind == SHARE_CALENDAR && !owner() ? SHARE_BUSY : SHARE_READ; // when somebody else is busy is theirs to tell
    for (int may = SHARE_BUSY; may <= SHARE_OTHER; may++) {
        if (may != now && (may < least || may > sh.most)) continue;
        if (may == now) c.at = c.n;
        c.name[c.n] = right_name(may), c.may[c.n++] = may;
    }
    return c;
}
static const char *what_happens(UI *ui, const char *who, int may) {
    static const char *const SAYS[][SHARE_ALL + 1] = {
        [SHARE_BOX] = {[SHARE_READ] = "%s will see every letter in this mailbox, also those that come later, but cannot change anything.",
                       [SHARE_WRITE] = "%s will see every letter in this mailbox, also those that come later, and can mark, move, delete and add letters. What they change is changed for you too.",
                       [SHARE_ALL] = "%s will see every letter in this mailbox, also those that come later, and can mark, move, delete and add letters, rename and delete the mailbox, make mailboxes inside it, and share it with others. What they change is changed for you too."},
        [SHARE_CALENDAR] = {[SHARE_BUSY] = "%s will see at what times you are busy, but not what is planned.",
                            [SHARE_READ] = "%s will see every event in this calendar with its place, guests and notes, but cannot change anything.",
                            [SHARE_WRITE] = "%s will see every event in this calendar with its place, guests and notes, and can add, change and delete events.",
                            [SHARE_ALL] = "%s will see every event in this calendar with its place, guests and notes, and can add, change and delete events, delete the calendar, and share it with others."},
        [SHARE_BOOK] = {[SHARE_READ] = "%s will see every contact in this address book with its addresses, numbers and notes, but cannot change anything.",
                        [SHARE_WRITE] = "%s will see every contact in this address book with its addresses, numbers and notes, and can add, change and delete contacts. What they change is changed for you too.",
                        [SHARE_ALL] = "%s will see every contact in this address book with its addresses, numbers and notes, and can add, change and delete contacts, delete the address book, and share it with others. What they change is changed for you too."}};
    static const char *const ENDS[] = {[SHARE_BOX] = "%s will no longer see this mailbox.", [SHARE_CALENDAR] = "%s will no longer see this calendar.", [SHARE_BOOK] = "%s will no longer see this address book."};
    static const char *const RENAMES[] = {[SHARE_CALENDAR] = "%s will see every event in this calendar with its place, guests and notes, and can add, change and delete events, rename and delete the calendar, and share it with others.",
                                          [SHARE_BOOK] = "%s will see every contact in this address book with its addresses, numbers and notes, and can add, change and delete contacts, rename and delete the address book, and share it with others. What they change is changed for you too."};
    const char *f = tr(may == SHARE_NONE ? ENDS[sh.kind] : may == SHARE_ALL && sh.renames && sh.kind != SHARE_BOX ? RENAMES[sh.kind] : SAYS[sh.kind][may]), *said = arena_printf(&ui->frame, f, who); // NOLINT: the formats above
    if (may == SHARE_NONE) return arena_printf(&ui->frame, "%s %s", said, tr("What they have copied or saved stays with them."));
    const Account *whose = owner();
    if (sh.kind == SHARE_BOX) said = arena_printf(&ui->frame, "%s %s", said, whose ? tr("The mailboxes inside it are not shared with it.") : tr("Your mailboxes inside it are not shared with it."));
    if (whose) said = arena_printf(&ui->frame, "%s %s", said, arena_printf(&ui->frame, tr("It belongs to %s."), sharer_name(whose)));
    return said;
}
static const char *title_of(void) { // of what is shared; NULL: it is gone
    const Mailbox *b = sh.kind == SHARE_BOX ? box_get(sh.id) : NULL;
    const Calendar *c = sh.kind == SHARE_CALENDAR ? cal_get(sh.id) : NULL;
    return b ? box_title(sh.id) : c ? c->name ? c->name : "" : sh.kind == SHARE_BOOK && book_get(sh.id) ? book_title(sh.id) : NULL;
}
// "Nino Beridze (nino@post.example)": a name alone could be anybody's
static const char *said(UI *ui, const char *email, const char *name) {
    if (!email || !*email) return name && *name ? name : tr("Someone unknown");
    const char *n = person_name(email, name);
    return str_ieq(n, email) ? email : arena_printf(&ui->frame, "%s (%s)", n, email);
}

static bool ours(int account) { const Account *a = account_get(account); return a && !a->parent; }
int share_here(ShareKind *kind) {
    int id = 0;
    *kind = app.view == VIEW_CALENDAR ? SHARE_CALENDAR : app.view == VIEW_CONTACTS ? SHARE_BOOK : SHARE_BOX;
    if (*kind == SHARE_BOX) id = app.query.box > 0 && !app.query.label && !app.search[0] ? app.query.box : 0;
    if (*kind == SHARE_CALENDAR) id = cal_default();
    for (int pass = 0; pass < 2 && !may_share(*kind, id); pass++) { // first our own
        for (int i = 0; i < cal_count() && *kind == SHARE_CALENDAR && !may_share(*kind, id); i++) if (ours(cal_at(i)->account) != pass) id = cal_at(i)->id;
        for (int i = 0; i < 2 * book_count() && *kind == SHARE_BOOK && !may_share(*kind, id); i++) {
            const AddressBook *b = book_at(i % book_count());
            if (ours(b->account) != pass && (i >= book_count() || b->is_default)) id = b->id;
        }
    }
    return may_share(*kind, id) ? id : 0;
}
const char *book_title(int book) {
    const AddressBook *b = book_get(book);
    const Account *a = b ? account_get(b->account) : NULL;
    int beside = 0;
    for (int i = 0; i < book_count(); i++) beside += b && book_at(i)->account == b->account;
    if (!a) return "";
    if (beside > 1 && *b->name) return b->name;
    if (a->parent) return arena_printf(&app.ui->frame, "%s (%s)", tr("Contacts"), sharer_name(a));
    return accounts_own() < 2 ? tr("Contacts") : arena_printf(&app.ui->frame, "%s (%s)", tr("Contacts"), a->email); // servers call the only one what they like
}
void shared_sign(float x, float y) { dl_icon(app.ui->d, IC_PEOPLE, x, y, 14, app.ui->t->text2); }

// ── The dialog ──────────────────────────────────────────────────
enum { ROW = 36, FOOT = 64 };
static float line_h(UI *ui) { return MAX(48, 10 + ui_line(ui, 20) + ui_line(ui, 18)); } // a name, and the address below it
static float rights_width(UI *ui) {
    float w = 0;
    for (int may = sh.kind == SHARE_CALENDAR ? SHARE_BUSY : SHARE_READ; may <= SHARE_OTHER; may++) w = MAX(w, text_width_l(ui->d, ui_type(ui, T_BODY), right_name(may), -1));
    return ceilf(w) + 48;
}
static void who_field(UI *ui, Rect r) {
    Id id = ID("share-who"), list = ID("share-found");
    Addr found[6];
    int n = sh.who.n ? contact_complete(sh.who.p, found, 6) : 0, take = -1;
    if (sh.who.n && addr_valid(sh.who.p)) n = 0; // it is all there
    if (fixed()) {
        dl_rect(ui->d, r, ui->t->hover, 6);
        ui_text(ui, rect(r.x + 10, r.y, r.w - 20, r.h), T_BODY, ui->t->text2, -1, sh.who.p ? sh.who.p : "");
        ui_access(ui, id, r, "label", tr("Who should see it"), sh.who.p);
        if (ui_popup_is_open(ui, list)) ui_popup_close(ui, list);
        sh.started = false; // the field has the focus again afterwards
        return;
    }
    if (!sh.started) ui_focus(ui, id), sh.started = true;
    if (n && ui_has_focus(ui, id)) { // before the field takes them
        if (ui_key(ui, KEY_DOWN, 0)) sh.row++;
        if (ui_key(ui, KEY_UP, 0)) sh.row--;
        sh.row = CLAMP(sh.row, -1, n - 1); // nobody is chosen until somebody is: a wrong one would see it
        if (sh.row >= 0 && (ui_key(ui, KEY_ENTER, 0) || ui_key(ui, KEY_TAB, 0))) take = sh.row;
    }
    const bool offered = ui_popup_is_open(ui, list);
    const int got = ui_field(ui, id, r, &sh.who, (FieldOpt){.placeholder = tr("Name or address")});
    if (got & FIELD_ESC && offered) ui_popup_close(ui, list); // a field keeps Esc from the popup below it, and from the dialog
    else if (got & FIELD_ESC) sh.open = false;
    if (got & FIELD_CHANGED) {
        sh.row = -1;
        if (sh.known) free(sh.trouble), sh.trouble = NULL; // else it stands below, with the button
        ui_repaint(ui); // the sentence below follows what is written
        if (sh.who.n && !ui_popup_is_open(ui, list)) ui_popup_open(ui, list, r);
    }
    ui_access(ui, id, r, "text", tr("Who should see it"), sh.who.p);
    int clicked = cal_people_list(ui, list, r, found, n, sh.row);
    if (clicked >= 0) take = clicked;
    if (take >= 0) cal_set_text(&sh.who, found[take].email), ui_focus(ui, id);
    if ((take >= 0 || !n) && ui_popup_is_open(ui, list)) ui_popup_close(ui, list);
}
// By name and address. Where somebody else here has the same ones, with what the server calls him: two of whom one cannot say which is which are not changed by guessing
static bool has_twin(UI *ui, const Principal *p) {
    const char *name = said(ui, principal_address(p), principal_name(p));
    bool twin = false;
    for (int i = 0; i < sh.with.n; i++) twin |= !principal_same(sh.with.v[i].who, p) && str_eq(said(ui, principal_address(sh.with.v[i].who), principal_name(sh.with.v[i].who)), name);
    for (int i = 0; i < sh.meant.n; i++) twin |= !principal_same(sh.meant.v[i], p) && str_eq(said(ui, principal_address(sh.meant.v[i]), principal_name(sh.meant.v[i])), name);
    return twin;
}
static const char *on_server(UI *ui, const Principal *p) { return arena_printf(&ui->frame, tr("On the server: %s"), principal_called(p)); }
static const char *told_apart(UI *ui, const Principal *p) {
    const char *name = said(ui, principal_address(p), principal_name(p));
    return has_twin(ui, p) ? arena_printf(&ui->frame, "%s, %s", name, on_server(ui, p)) : name;
}
static void ask_about(const Principal *who, int then) {
    free(sh.written);
    sh.written = NULL;
    for (int i = 0; i < sh.meant.n; i++) principal_drop(sh.meant.v[i]);
    sh.meant.n = 0;
    principal_hold(who); // it may be the one that goes
    principal_drop(sh.whom);
    sh.whom = (Principal *)who;
    sh.then = then;
    sh.asking = true;
}
static void person_row(UI *ui, Rect r, const Person *p, int i, float rw, bool stacked) {
    const Theme *t = ui->t;
    const char *own = principal_name(p->who), *email = principal_address(p->who) ? principal_address(p->who) : "", *name = p->me ? tr("You") : *email ? person_name(email, own) : said(ui, NULL, own);
    Addr a = {(char *)(p->me && own ? own : name), (char *)(*email ? email : name)};
    stamp_view(rect(r.x, r.y + 7, 28, 34), &a, 0, 0);
    const char *under = *email ? str_ieq(name, email) ? "" : email : tr("No address shown"), *which = name;
    if (!p->me && has_twin(ui, p->who)) under = arena_printf(&ui->frame, *under ? "%s, %s" : "%s", on_server(ui, p->who), under), which = told_apart(ui, p->who); // NOLINT: first what tells them apart
    const bool two = *under;
    const float tall = line_h(ui), l1 = ui_line(ui, 20), l2 = ui_line(ui, 18), at = r.y + roundf((tall - l1 - l2) / 2);
    Rect text = rect(r.x + 40, r.y, r.w - 40 - (stacked ? 0 : rw + 8) - 36, tall);
    ui_text(ui, two ? rect(text.x, at, text.w, l1) : text, T_BODY, t->text, -1, name);
    if (two) ui_text(ui, rect(text.x, at + l1, text.w, l2), T_SMALL, t->text2, -1, under);
    if (text_width_l(ui->d, ui_type(ui, T_SMALL), under, -1) > text.w) ui_tooltip(ui, ID("share-name%d", i), text, under);
    ui_access(ui, ID("share-name%d", i), text, "label", two ? arena_printf(&ui->frame, "%s, %s", name, under) : name, p->me ? own_right(p->may) : right_name(p->may));
    const Choices c = choices(p->may);
    int may = c.at;
    Rect sr = stacked ? rect(text.x, r.y + tall, r.w - 40, ROW) : rect(r.x + r.w - rw - 36, r.y + 6, rw, ROW);
    if (p->me) { ui_text(ui, stacked ? sr : rect(sr.x + 10, sr.y, sr.w + 26, sr.h), T_BODY, t->text2, -1, own_right(p->may)); return; } // whoever takes that away from himself cannot give it back
    Id sid = ID("share-may%d", i);
    if (ui_select(ui, sid, sr, c.name, c.n, &may) && may != c.at && !sh.waiting && !sh.stuck) ask_about(p->who, c.may[may]);
    ui_access(ui, sid, sr, "combobox", arena_printf(&ui->frame, tr("What %s may do"), which), c.name[c.at]);
    Rect out = rect(r.x + r.w - 30, r.y + 9, 30, 30);
    if (ui_icon_button(ui, ID("share-out%d", i), out, IC_CLOSE, tr("Stop sharing"), BTN_SMALL) && !sh.waiting && !sh.stuck) ask_about(p->who, SHARE_NONE);
    ui_access(ui, ID("share-out%d", i), out, "button", arena_printf(&ui->frame, tr("Stop sharing with %s"), which), NULL);
}
// The server names several for one address: all of them stand there, and a click says which. Two that read the same get what the server calls them beside it
static void which_one(UI *ui, int may) {
    const float w = MIN(520, ui->w - 32), in_w = w - 48, bw = ui_button_width(ui, IC_NONE, tr("Share"), BTN_PLAIN), tall = line_h(ui), l1 = ui_line(ui, 20), l2 = ui_line(ui, 18), gap = roundf((tall - l1 - l2) / 2);
    const char *text = arena_printf(&ui->frame, "%s %s", arena_printf(&ui->frame, tr("Your mail server names several people with the address %s."), sh.written), what_happens(ui, tr("Whoever you choose"), sh.then));
    const float th = dl_paragraph(NULL, ui_type(ui, T_BODY), rect(0, 0, in_w, 0), 20, 0, 0, text, (int)strlen(text)), all = (float)sh.meant.n * tall;
    const Principal *chosen = NULL;
    Rect b;
    if (ui_modal_begin(ui, fixed_id("share-which"), &sh.asking, w, MIN(20 + 28 + 8 + th + 12 + all + FOOT, ui->h - 32), &b)) {
        Rect in = rect(b.x + 24, b.y + 20, in_w, b.h);
        heading_text(ui, cut_top(&in, 28), tr("Who do you mean?"));
        cut_top(&in, 8);
        const Rect says = cut_top(&in, th);
        dl_paragraph(ui->d, ui_type(ui, T_BODY), says, 20, 0, ui->t->text, text, (int)strlen(text));
        ui_access(ui, ID("share-which-says"), says, "status", text, NULL);
        cut_top(&in, 12);
        const Rect view = rect(b.x, in.y, b.w, b.y + b.h - FOOT - in.y);
        Scroll s = ui_scroll_begin(ui, ID("share-which-list"), view, all);
        for (int i = 0; i < sh.meant.n; i++) {
            const Principal *p = sh.meant.v[i];
            const char *name = said(ui, principal_address(p), principal_name(p)), *go = tr("Share");
            bool twin = false;
            for (int k = 0; k < sh.meant.n; k++) twin |= k != i && str_eq(said(ui, principal_address(sh.meant.v[k]), principal_name(sh.meant.v[k])), name);
            const char *email = principal_address(p) ? principal_address(p) : "", *under = twin ? arena_printf(&ui->frame, *email ? "%s, %s" : "%s", arena_printf(&ui->frame, tr("On the server: %s"), principal_called(p)), email) : email; // first what tells them apart: it may be cut behind // NOLINT
            const Rect r = rect(in.x, view.y - *s.offset + (float)i * tall, in_w, tall), at = rect(r.x + r.w - bw, r.y + 6, bw, ROW);
            ui_text(ui, rect(r.x, r.y + gap, r.w - bw - 12, l1), T_BODY, ui->t->text, -1, *email ? person_name(email, principal_name(p)) : name);
            ui_text(ui, rect(r.x, r.y + gap + l1, r.w - bw - 12, l2), T_SMALL, ui->t->text2, -1, under);
            if (twin) name = arena_printf(&ui->frame, "%s, %s", name, arena_printf(&ui->frame, tr("On the server: %s"), principal_called(p)));
            ui_access(ui, ID("share-one%d", i), rect(r.x, r.y, r.w - bw - 12, tall), "label", name, NULL);
            if (ui_button(ui, ID("share-this%d", i), at, IC_NONE, go, BTN_PLAIN)) chosen = p;
            ui_access(ui, ID("share-this%d", i), at, "button", arena_printf(&ui->frame, tr("Share with %s"), name), NULL);
        }
        ui_scroll_end(ui, &s);
        const char *no = tr("Cancel");
        const float cw = ui_button_width(ui, IC_NONE, no, BTN_PLAIN);
        if (ui_button(ui, ID("share-none"), rect(in.x + in_w - cw, b.y + b.h - FOOT + 14, cw, ROW), IC_NONE, no, BTN_PLAIN)) sh.asking = false;
        ui_modal_end(ui);
    }
    if (!chosen) return;
    sh.asking = false;
    principal_hold(chosen);
    principal_drop(sh.whom);
    sh.whom = (Principal *)chosen;
    give(sh.whom, may, true);
}
void share_view(void) {
    UI *ui = app.ui;
    if (!sh.open) return;
    const Theme *t = ui->t;
    const char *called = title_of();
    if (!called || !may_share(sh.kind, sh.id)) { sh.open = false; sh.serial++; return; } // deleted, or its account went away
    if (sh.again && (sh.waiting || online())) sh.reread |= !sh.waiting, sh.again = false;
    if (sh.reread && !sh.asking && !(sh.waiting && sh.adding)) sh.reread = sh.known = false, share_list(sh.kind, sh.id, told, ask_next(false));
    TextStyle body_type = ui_type(ui, T_BODY);
    float w = MIN(560, ui->w - 32), in_w = w - 48, rw = MIN(rights_width(ui), in_w * .6f), list_w = in_w;
    bool stacked = in_w < rw + ui_line(ui, 220), ready = sh.who.n && addr_valid(sh.who.p);
    const char *trouble = sh.trouble ? arena_printf(&ui->frame, "%s", sh.trouble) : NULL; // typing or trying again frees it in the middle of the frame
    const char *text = trouble && sh.known ? trouble : ready ? what_happens(ui, said(ui, sh.who.p, NULL), sh.may) : tr("You can share it with people whose mail is on the same server.");
    if (!trouble && !ready && owner()) text = arena_printf(&ui->frame, "%s %s", arena_printf(&ui->frame, tr("It belongs to %s."), sharer_name(owner())), text);
    float th = MAX(40, dl_paragraph(NULL, body_type, rect(0, 0, in_w, 0), 20, 0, 0, text, (int)strlen(text)));
    float top = 20 + 28 + 14 + ROW + (stacked ? ROW + 8 : 0) + 10 + th + 14, LINE = line_h(ui), each = stacked ? LINE + ROW + 12 : LINE;
    // Why the list is not there: in as many lines as it takes, and the button below them where there is no room beside
    const char *again = tr("Try again"), *failed = !sh.known ? trouble : NULL;
    const float bw = failed ? ui_button_width(ui, IC_NONE, again, BTN_PLAIN) : 0;
    const bool under = failed && in_w - bw - 12 < 260 * ui->text_scale;
    const float fw = under ? in_w : in_w - bw - 12, fh = failed ? dl_paragraph(NULL, body_type, rect(0, 0, fw, 0), 20, 0, 0, failed, -1) : 0;
    const float none = failed ? MAX(LINE, fh + 16) + (under ? ROW + 8 : 0) : LINE, below = 1 + 14 + 28 + (sh.with.n ? (float)sh.with.n * each : none) + 10;
    Rect b;
    int press = 0; // 1 share, 2 done
    char *title = arena_printf(&ui->frame, tr("Share “%s”"), called);
    if (ui_modal_begin(ui, fixed_id("share"), &sh.open, w, MIN(top + below + FOOT, ui->h - 32), &b)) {
        Rect in = rect(b.x + 24, b.y + 20, in_w, b.h);
        heading_text(ui, cut_top(&in, 28), title);
        cut_top(&in, 14);
        Rect line = cut_top(&in, ROW), right = cut_right(&line, stacked ? 0 : rw);
        if (stacked) cut_top(&in, 8), right = cut_top(&in, ROW);
        else line.w -= 8;
        who_field(ui, line);
        const Choices c = choices(sh.may);
        int at = c.at;
        if (fixed()) dl_rect(ui->d, right, t->hover, 6), ui_text(ui, rect(right.x + 10, right.y, right.w - 20, right.h), T_BODY, t->text2, -1, c.name[at]);
        else ui_select(ui, ID("share-may"), right, c.name, c.n, &at);
        sh.may = c.may[at];
        ui_access(ui, ID("share-may"), right, "combobox", tr("What they may do"), c.name[at]);
        cut_top(&in, 10);
        Rect tr_ = cut_top(&in, th);
        dl_paragraph(ui->d, body_type, tr_, 20, 0, trouble && sh.known ? t->danger : ready ? t->text : t->text2, text, (int)strlen(text));
        ui_access(ui, ID("share-says"), tr_, "status", text, NULL);
        if (sh.with.n && !ready && !trouble) ui_access_quiet(ui, ID("share-says")); // the advice for the first time comes back after each one; "Can read" was said
        cut_top(&in, 14);

        // Who sees it now
        dl_rect(ui->d, rect(b.x + 1, in.y, b.w - 2, 1), t->line, 0);
        Rect view = rect(b.x, in.y + 1, b.w, b.y + b.h - FOOT - in.y - 1);
        Scroll s = ui_scroll_begin(ui, ID("share-list"), view, below);
        float y = view.y - *s.offset + 14;
        const char *head = tr("Who sees it now");
        ui_text(ui, rect(in.x, y, list_w, 24), T_BODY_MED, t->text, -1, head);
        ui_access(ui, ID("share-head"), rect(in.x, y, list_w, 24), "heading", head, NULL);
        if (sh.waiting) ui_spinner(ui, in.x + list_w - 10, y + 12, 7, t->text2);
        y += 28;
        if (!sh.known) {
            if (failed) {
                const float room = MAX(LINE, fh + 16);
                Rect why = rect(in.x, y + roundf((room - fh) / 2), fw, fh);
                dl_paragraph(ui->d, body_type, why, 20, 0, t->danger, failed, -1);
                ui_access(ui, ID("share-trouble"), why, "status", failed, NULL);
                if (ui_button(ui, ID("share-again"), under ? rect(in.x, y + room, bw, ROW) : rect(in.x + list_w - bw, y + roundf((room - ROW) / 2), bw, ROW), IC_NONE, again, BTN_PLAIN)) {
                    if (online()) share_list(sh.kind, sh.id, told, ask_next(false));
                    else sh.again = true, mail_sync_now(); // the next try of the connection may be a minute away: now, as the same button does over the window
                }
            } else ui_text(ui, rect(in.x, y, list_w, LINE), T_BODY, t->text2, -1, tr("Asking the server"));
        } else if (!sh.with.n) {
            const char *only = tr("Nobody but you.");
            ui_text(ui, rect(in.x, y, list_w, LINE), T_BODY, t->text2, -1, only);
            ui_access(ui, ID("share-nobody"), rect(in.x, y, list_w, LINE), "label", only, NULL);
        }
        for (int i = 0; i < sh.with.n; i++, y += each) person_row(ui, rect(in.x, y, list_w, each), &sh.with.v[i], i, rw, stacked);
        ui_scroll_end(ui, &s);

        dl_rect(ui->d, rect(b.x + 1, b.y + b.h - FOOT, b.w - 2, 1), t->line, 0);
        Rect foot = rect(in.x, b.y + b.h - FOOT + 14, in_w, ROW);
        bool can = ready && sh.known && !sh.waiting && !sh.stuck;
        if (ui_button(ui, ID("share-go"), cut_left(&foot, ui_button_width(ui, IC_NONE, tr("Share"), BTN_PRIMARY)), IC_NONE, tr("Share"), BTN_PRIMARY | (can ? 0 : BTN_DISABLED))) press = 1;
        cut_left(&foot, 8);
        if (ui_button(ui, ID("share-done"), cut_left(&foot, ui_button_width(ui, IC_NONE, tr("Done"), BTN_PLAIN)), IC_NONE, tr("Done"), BTN_PLAIN)) press = 2;
        if (ui_key(ui, KEY_ENTER, MOD_CTRL)) press = 1;
        if (press == 1 && !can) press = 0;
        ui_modal_end(ui);
    }
    if (press == 1) {
        Order *o = xmalloc(sizeof *o);
        ask_next(true);
        *o = (Order){sh.kind, sh.id, sh.may, sh.serial, xstrdup(sh.who.p)};
        share_find(sh.kind, sh.id, o->address, found, o);
    }
    if (press == 2) sh.open = false;
    if (!sh.open) { sh.serial++; sh.asking = false; return; } // what was asked for is done all the same
    if (!sh.asking) return;
    const int may = sh.then == SHARE_ALL && sh.renames && sh.kind != SHARE_BOX ? SHARE_ALL | SHARE_RENAMES : sh.then; // as it is said
    if (sh.meant.n > 1) { which_one(ui, may); return; }
    const char *whom = told_apart(ui, sh.whom);
    if (sh.written) {
        const char *own = principal_address(sh.whom), *who = !principal_now(sh.whom) ? arena_printf(&ui->frame, tr("Your mail server does not say whose address %s is now. It was that of %s, who shares something with you. If somebody else has it by now, they get nothing, and this person does."), sh.written, whom)
            : !own || !str_ieq(own, sh.written) ? arena_printf(&ui->frame, tr("For the address %s your mail server names %s."), sh.written, whom) : NULL;
        const char *what = what_happens(ui, whom, sh.then);
        if (ui_confirm(ui, fixed_id("share-meant"), &sh.asking, tr("Is this who you mean?"), who ? arena_printf(&ui->frame, "%s %s", who, what) : what, tr("Share"), false) == 1)
            give(sh.whom, may, true);
        return;
    }
    bool out = sh.then == SHARE_NONE;
    if (ui_confirm(ui, fixed_id("share-ask"), &sh.asking, out ? tr("Stop sharing?") : tr("Change what they may do?"), what_happens(ui, whom, sh.then), out ? tr("Stop sharing") : tr("Change"), out) == 1)
        give(sh.whom, out ? may : may | SHARE_THERE, false);
}
