// Letting others see a mailbox, a calendar or an address book, or change it. Nothing of it is kept here: the
// list is the server's, and what is about to happen is said before it does.
#include "app/calendar.h"
#include "app/shell.h"
#include <math.h>

typedef struct { char *id, *name, *email; int may; } Person;
static struct {
    bool open, started;
    ShareKind kind;
    int id;
    int serial;             // of the last question: older answers find nobody
    bool waiting;           // for its answer
    bool adding;            // it was the one from the field
    bool known;             // the list is here
    char *trouble;
    Vec(Person) with;
    Buf who;
    int row, may;           // of the list below the field; what the next one may do
    // Asked before it is done to somebody who is on the list already
    bool asking;
    char *whom, *whom_said;
    int then;
} sh;

static void forget(void) {
    for (int i = 0; i < sh.with.n; i++) free(sh.with.v[i].id), free(sh.with.v[i].name), free(sh.with.v[i].email);
    sh.with.n = 0;
}
static char *copy(const char *s) { return s ? xstrdup(s) : NULL; }
static void told(const Share *s, int n, const char *err, void *user) {
    if ((int)(intptr_t)user != sh.serial) return;
    sh.waiting = false;
    free(sh.trouble);
    sh.trouble = copy(err);
    if (!err) {
        forget();
        for (int i = 0; i < n; i++) vec_push(&sh.with, ((Person){copy(s[i].id), copy(s[i].name), copy(s[i].email), CLAMP(s[i].may, SHARE_BUSY, SHARE_OTHER)}));
        sh.known = true;
        if (sh.adding) cal_set_text(&sh.who, ""), sh.may = SHARE_READ; // the next one begins with little again
    }
    if (app.ui) ui_repaint(app.ui);
}
// A change that is refused after the dialog was closed must not pass for done
static void changed(const Share *s, int n, const char *err, void *user) {
    if (err && (int)(intptr_t)user != sh.serial && app.ui) ui_toast(app.ui, err, NULL, NULL, NULL);
    told(s, n, err, user);
}
static void *ask_next(bool adding) {
    sh.waiting = true;
    sh.adding = adding;
    free(sh.trouble);
    sh.trouble = NULL;
    return (void *)(intptr_t)++sh.serial;
}
void share_open(ShareKind kind, int id) {
    if (!may_share(kind, id)) return;
    sh.open = true;
    sh.started = sh.known = sh.asking = false;
    sh.kind = kind;
    sh.id = id;
    sh.may = SHARE_READ;
    sh.row = -1;
    cal_set_text(&sh.who, "");
    forget();
    share_list(kind, id, told, ask_next(false));
    if (app.ui) ui_repaint(app.ui);
}

// ── In words ────────────────────────────────────────────────────
static const char *right_name(int may) {
    static const char *const NAMES[] = {[SHARE_BUSY] = "Can see when you are busy", [SHARE_READ] = "Can read", [SHARE_WRITE] = "Can read and change", [SHARE_ALL] = "Can do everything", [SHARE_OTHER] = "Other rights"};
    return tr(NAMES[may]);
}
static int least(void) { return sh.kind == SHARE_CALENDAR ? SHARE_BUSY : SHARE_READ; } // the choices are from this one to SHARE_ALL
static int right_names(const char *names[], int now) { // now: what somebody has; other rights stand there only for whoever has them
    int n = 0;
    for (int may = least(); may <= SHARE_ALL; may++) names[n++] = right_name(may);
    if (now == SHARE_OTHER) names[n++] = right_name(now);
    return n;
}
enum { NAMES_MAX = SHARE_OTHER + 1 };
static const char *what_happens(UI *ui, const char *who, int may) {
    static const char *const SAYS[][SHARE_ALL + 1] = {
        [SHARE_BOX] = {[SHARE_READ] = "%s will see every letter in this mailbox, also those that come later, but cannot change anything.",
                       [SHARE_WRITE] = "%s will see every letter in this mailbox, also those that come later, and can mark, move, delete and add letters. What they change is changed for you too.",
                       [SHARE_ALL] = "%s will see every letter in this mailbox, also those that come later, and can do everything with it that you can: also rename and delete it, make mailboxes inside it, and share it with others."},
        [SHARE_CALENDAR] = {[SHARE_BUSY] = "%s will see at what times you are busy, but not what is planned.",
                            [SHARE_READ] = "%s will see every event in this calendar with its place, guests and notes, but cannot change anything.",
                            [SHARE_WRITE] = "%s will see every event in this calendar with its place, guests and notes, and can add, change and delete events.",
                            [SHARE_ALL] = "%s will see every event in this calendar with its place, guests and notes, and can do everything with it that you can: also rename and delete it, and share it with others."},
        [SHARE_BOOK] = {[SHARE_READ] = "%s will see every contact in this address book with its addresses, numbers and notes, but cannot change anything.",
                        [SHARE_WRITE] = "%s will see every contact in this address book with its addresses, numbers and notes, and can add, change and delete contacts. What they change is changed for you too.",
                        [SHARE_ALL] = "%s will see every contact in this address book with its addresses, numbers and notes, and can do everything with it that you can: also rename and delete it, and share it with others."}};
    static const char *const ENDS[] = {[SHARE_BOX] = "%s will no longer see this mailbox.", [SHARE_CALENDAR] = "%s will no longer see this calendar.", [SHARE_BOOK] = "%s will no longer see this address book."};
    const char *f = tr(may == SHARE_NONE ? ENDS[sh.kind] : SAYS[sh.kind][may]), *said = arena_printf(&ui->frame, f, who); // NOLINT: the formats above
    if (may == SHARE_NONE) return arena_printf(&ui->frame, "%s %s", said, tr("What they have copied or saved stays with them."));
    return sh.kind == SHARE_BOX ? arena_printf(&ui->frame, "%s %s", said, tr("Your mailboxes inside it are not shared with it.")) : said;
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

int share_here(ShareKind *kind) {
    int id = 0;
    *kind = app.view == VIEW_CALENDAR ? SHARE_CALENDAR : app.view == VIEW_CONTACTS ? SHARE_BOOK : SHARE_BOX;
    if (*kind == SHARE_BOX) id = app.query.box > 0 && !app.query.label && !app.search[0] ? app.query.box : 0;
    if (*kind == SHARE_CALENDAR) for (int i = -1; i < cal_count() && !may_share(*kind, id); i++) id = i < 0 ? cal_default() : cal_at(i)->id;
    for (int i = 0; i < 2 * book_count() && *kind == SHARE_BOOK && !may_share(*kind, id); i++) if (i >= book_count() || book_at(i)->is_default) id = book_at(i % book_count())->id;
    return may_share(*kind, id) ? id : 0;
}
const char *book_title(int book) {
    const AddressBook *b = book_get(book);
    const Account *a = b ? account_get(b->account) : NULL;
    int beside = 0;
    for (int i = 0; i < book_count(); i++) beside += b && book_at(i)->account == b->account;
    if (!a) return "";
    if (beside > 1 && *b->name) return b->name;
    return accounts_own() < 2 ? tr("Contacts") : arena_printf(&app.ui->frame, "%s (%s)", tr("Contacts"), a->email); // servers call the only one what they like
}
void shared_sign(float x, float y) { dl_icon(app.ui->d, IC_PEOPLE, x, y, 14, app.ui->t->text2); }

// ── The dialog ──────────────────────────────────────────────────
enum { ROW = 36, FOOT = 64 };
static float line_h(UI *ui) { return MAX(48, 10 + ui_line(ui, 20) + ui_line(ui, 18)); } // a name, and the address below it
static float rights_width(UI *ui) {
    float w = 0;
    for (int may = least(); may <= SHARE_OTHER; may++) w = MAX(w, text_width_l(ui->d, ui_type(ui, T_BODY), right_name(may), -1));
    return ceilf(w) + 48;
}
static void who_field(UI *ui, Rect r) {
    Id id = ID("share-who"), list = ID("share-found");
    Addr found[6];
    int n = sh.who.n ? contact_complete(sh.who.p, found, 6) : 0, take = -1;
    if (sh.who.n && addr_valid(sh.who.p)) n = 0; // it is all there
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
        free(sh.trouble);
        sh.trouble = NULL;
        ui_repaint(ui); // the sentence below follows what is written
        if (sh.who.n && !ui_popup_is_open(ui, list)) ui_popup_open(ui, list, r);
    }
    ui_access(ui, id, r, "text", tr("Who should see it"), sh.who.p);
    int clicked = cal_people_list(ui, list, r, found, n, sh.row);
    if (clicked >= 0) take = clicked;
    if (take >= 0) cal_set_text(&sh.who, found[take].email), ui_focus(ui, id);
    if ((take >= 0 || !n) && ui_popup_is_open(ui, list)) ui_popup_close(ui, list);
}
static void ask_about(UI *ui, const Person *p, int then) {
    free(sh.whom);
    free(sh.whom_said);
    sh.whom = xstrdup(p->id);
    sh.whom_said = xstrdup(said(ui, p->email, p->name));
    sh.then = then;
    sh.asking = true;
}
static void person_row(UI *ui, Rect r, const Person *p, int i, float rw, bool stacked) {
    const Theme *t = ui->t;
    const char *email = p->email ? p->email : "", *name = *email ? person_name(email, p->name) : said(ui, NULL, p->name);
    Addr a = {(char *)name, (char *)(*email ? email : name)};
    stamp_view(rect(r.x, r.y + 7, 28, 34), &a, 0, 0);
    const char *under = *email ? str_ieq(name, email) ? "" : email : tr("No address shown");
    const bool two = *under;
    const float tall = line_h(ui), l1 = ui_line(ui, 20), l2 = ui_line(ui, 18), at = r.y + roundf((tall - l1 - l2) / 2);
    Rect text = rect(r.x + 40, r.y, r.w - 40 - (stacked ? 0 : rw + 8) - 36, tall);
    ui_text(ui, two ? rect(text.x, at, text.w, l1) : text, T_BODY, t->text, -1, name);
    if (two) ui_text(ui, rect(text.x, at + l1, text.w, l2), T_SMALL, t->text2, -1, under);
    if (text_width_l(ui->d, ui_type(ui, T_SMALL), under, -1) > text.w) ui_tooltip(ui, ID("share-name%d", i), text, under);
    ui_access(ui, ID("share-name%d", i), text, "label", two ? arena_printf(&ui->frame, "%s, %s", name, under) : name, right_name(p->may));
    const char *names[NAMES_MAX];
    const int n = right_names(names, p->may), now = p->may == SHARE_OTHER ? n - 1 : p->may - least();
    int may = now;
    Rect sr = stacked ? rect(text.x, r.y + tall, r.w - 40, ROW) : rect(r.x + r.w - rw - 36, r.y + 6, rw, ROW);
    Id sid = ID("share-may%d", i);
    if (ui_select(ui, sid, sr, names, n, &may) && may != now && !sh.waiting) ask_about(ui, p, may + least());
    ui_access(ui, sid, sr, "combobox", arena_printf(&ui->frame, tr("What %s may do"), name), names[now]);
    Rect out = rect(r.x + r.w - 30, r.y + 9, 30, 30);
    if (ui_icon_button(ui, ID("share-out%d", i), out, IC_CLOSE, tr("Stop sharing"), BTN_SMALL) && !sh.waiting) ask_about(ui, p, SHARE_NONE);
    ui_access(ui, ID("share-out%d", i), out, "button", arena_printf(&ui->frame, tr("Stop sharing with %s"), name), NULL);
}
void share_view(void) {
    UI *ui = app.ui;
    if (!sh.open) return;
    const Theme *t = ui->t;
    const char *called = title_of();
    if (!called || !may_share(sh.kind, sh.id)) { sh.open = false; sh.serial++; return; } // deleted, or its account went away
    TextStyle body_type = ui_type(ui, T_BODY);
    float w = MIN(560, ui->w - 32), in_w = w - 48, rw = MIN(rights_width(ui), in_w * .6f), list_w = in_w;
    bool stacked = in_w < rw + ui_line(ui, 220), ready = sh.who.n && addr_valid(sh.who.p);
    const char *trouble = sh.trouble ? arena_printf(&ui->frame, "%s", sh.trouble) : NULL; // typing or trying again frees it in the middle of the frame
    const char *text = trouble && sh.known ? trouble : ready ? what_happens(ui, said(ui, sh.who.p, NULL), sh.may) : tr("You can share it with people whose mail is on the same server.");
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
        const char *names[NAMES_MAX];
        const int n = right_names(names, SHARE_NONE);
        int may = sh.may - least();
        ui_select(ui, ID("share-may"), right, names, n, &may);
        sh.may = may + least();
        ui_access(ui, ID("share-may"), right, "combobox", tr("What they may do"), names[may]);
        cut_top(&in, 10);
        Rect tr_ = cut_top(&in, th);
        dl_paragraph(ui->d, body_type, tr_, 20, 0, trouble && sh.known ? t->danger : ready ? t->text : t->text2, text, (int)strlen(text));
        ui_access(ui, ID("share-says"), tr_, "status", text, NULL);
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
                if (ui_button(ui, ID("share-again"), under ? rect(in.x, y + room, bw, ROW) : rect(in.x + list_w - bw, y + roundf((room - ROW) / 2), bw, ROW), IC_NONE, again, BTN_PLAIN)) share_list(sh.kind, sh.id, told, ask_next(false));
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
        bool can = ready && sh.known && !sh.waiting;
        if (ui_button(ui, ID("share-go"), cut_left(&foot, ui_button_width(ui, IC_NONE, tr("Share"), BTN_PRIMARY)), IC_NONE, tr("Share"), BTN_PRIMARY | (can ? 0 : BTN_DISABLED))) press = 1;
        cut_left(&foot, 8);
        if (ui_button(ui, ID("share-done"), cut_left(&foot, ui_button_width(ui, IC_NONE, tr("Done"), BTN_PLAIN)), IC_NONE, tr("Done"), BTN_PLAIN)) press = 2;
        if (ui_key(ui, KEY_ENTER, MOD_CTRL)) press = 1;
        if (press == 1 && !can) press = 0;
        ui_modal_end(ui);
    }
    if (press == 1) share_set(sh.kind, sh.id, arena_printf(&ui->frame, "%s", sh.who.p), sh.may, changed, ask_next(true));
    if (press == 2) sh.open = false;
    if (!sh.open) { sh.serial++; sh.asking = false; return; } // what was asked for is done all the same
    if (!sh.asking) return;
    bool out = sh.then == SHARE_NONE;
    if (ui_confirm(ui, fixed_id("share-ask"), &sh.asking, out ? tr("Stop sharing?") : tr("Change what they may do?"), what_happens(ui, sh.whom_said, sh.then), out ? tr("Stop sharing") : tr("Change"), out) == 1)
        share_set(sh.kind, sh.id, sh.whom, sh.then, changed, ask_next(false));
}
