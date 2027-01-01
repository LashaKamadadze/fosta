// What every view uses: opening things, pickers, stamps with photos, icons for
// files and mailboxes, notifications, letters in windows of their own.
#include "app/calendar.h"
#include "app/compose.h"
#include "app/contacts.h"
#include "app/prefs.h"
#include "app/reader.h"
#include "app/reader_look.h"
#include "app/shell.h"
#include "base/loop.h"
#include "sys/a11y.h"
#include <math.h>
#include <time.h>

int search_home, search_letter; // search_letter: the one that was open already
static int search_label; // the label we came from
bool search_here;

// ── Rows, threads, letters ──────────────────────────────────────
int row_thread(int id) {
    if (app.query.threads) return id;
    Email *e = email_get(id);
    return e ? e->thread : 0;
}
Email *row_email(int id) {
    if (!app.query.threads) return email_get(id);
    Thread *t = thread_get(id);
    Email *best = NULL;
    for (int i = t ? t->emails.n - 1 : -1; i >= 0; i--) {
        Email *e = email_get(t->emails.v[i]);
        if (!e) continue;
        if (!best) best = e;
        // The newest one that is where we are: in the inbox not our own answer
        for (int k = 0; app.query.box > 0 && k < e->boxes.n; k++) if (e->boxes.v[k] == app.query.box) return e;
        if (app.query.box <= 0 && !(e->flags & F_DRAFT)) return e;
    }
    return best;
}
bool email_sealed(const Email *e) { return email_seal(e) != SEALED_NO; } // not known yet: rather encrypted than in the clear
void clear_selection(void) { app.selected.n = 0; }

// ── Opening ─────────────────────────────────────────────────────
// To take a notification away once its letter was dealt with, and to know whom an answer is for when the letter is gone
static struct { int email, note; char who[200], subject[200]; bool sealed; } shown_notes[16];
static int next_note;
static void note_gone(int email) {
    for (int i = 0; i < COUNT(shown_notes); i++) if (shown_notes[i].email == email && shown_notes[i].note) {
        notify_close(shown_notes[i].note);
        shown_notes[i].email = shown_notes[i].note = 0;
    }
}
static void note_shown(int note, const Email *e) { // e NULL: it is about several
    typeof(&shown_notes[0]) n = &shown_notes[next_note];
    n->email = e ? e->id : 0, n->note = note, n->sealed = e && email_sealed(e);
    snprintf(n->who, sizeof n->who, "%s", e && e->from.n && e->from.v[0].email ? e->from.v[0].email : "");
    snprintf(n->subject, sizeof n->subject, "%s", e && e->subject ? e->subject : "");
    next_note = (next_note + 1) % COUNT(shown_notes);
}
static int read_timer, read_thread_id;
static void read_now(void *user) {
    (void)user;
    read_timer = 0;
    Thread *t = app.thread == read_thread_id ? thread_get(app.thread) : NULL;
    if (!t) return;
    Vec(int) v = {0};
    for (int i = 0; i < t->emails.n; i++) {
        Email *e = email_get(t->emails.v[i]);
        if (e && !(e->flags & F_SEEN)) vec_push(&v, e->id), note_gone(e->id);
    }
    if (v.n) act_seen(v.v, v.n);
    vec_free(&v);
    if (app.ui) ui_repaint(app.ui);
}

// ── What was pressed last ───────────────────────────────────────
static double pressed_at; // when a key or a button was, in any window
static u32 presses;        // and how many there have been
static const UI *pressed_in;
static int pressed_key;
u32 window_presses(void) { return presses; }
bool window_last(const UI *ui) { return pressed_in == ui; }
void window_pressed(const UI *ui, const Event *e) {
    const bool words = (e->type == EV_TEXT || e->type == EV_PREEDIT) && e->text && *e->text;
    if (!words && ((e->type != EV_KEY && e->type != EV_BUTTON) || !e->down)) return;
    pressed_at = now_s(), presses += !words, pressed_in = ui;
    if (!words) pressed_key = e->type == EV_KEY ? e->key : 0;
}

// ── Waiting for the words of a letter ───────────────────────────
static struct { int serial, what, box, label, cursor, thread, email; WhenHere then; bool beside, typing; u32 presses; View view; } want; // the last wish counts
static void loading_shown(void *user) { (void)user; }
static bool letter_has_window(int email);
// Who presses Reply and writes on at once writes into the answer, also when it opens a moment later: until then his words are
// no shortcuts for the list. They wait here, and go in when it stands there. Esc is the way out
static Vec(Event) ahead;
static bool ahead_due; // the letter is there, and gets them in a moment
static bool turned;    // a click since: he is somewhere else, and what he presses now is for that
static int asked_by;    // the key it was asked for with: pressed once more in impatience it is no word
static void ahead_drop(void) { for (int i = 0; i < ahead.n; i++) free((char *)ahead.v[i].text); vec_free(&ahead); }
static void ahead_in(void *user) {
    Composer *c = app.composers.n ? app.composers.v[app.composers.n - 1] : NULL;
    UI *ui = c && !c->dead && c->num == (int)(intptr_t)user ? c->ui : NULL;
    ahead_due = false;
    for (int i = 0; ui && i < ahead.n; i++) ui_event(ui, &ahead.v[i]);
    ahead_drop();
}
bool ahead_takes(const UI *ui, const Event *e) {
    if (app.locked || (!want.then && !ahead_due)) { ahead_drop(); return false; }
    if (want.then && e->type == EV_KEY && e->down && e->key == KEY_ESC) { want.then = NULL, toasts_gone(loading_shown), ahead_drop(); return true; }
    turned |= e->type == EV_BUTTON && e->down;
    if (turned || (ui_typing((UI *)ui) && !ahead_due)) return false; // he has gone to a field, and these words are for that
    static bool again;
    if (e->type == EV_TEXT && again) { again = false; return true; }
    again = false;
    const bool words = e->type == EV_TEXT || (e->type == EV_KEY && e->down && !(e->mods & (MOD_CTRL | MOD_ALT | MOD_SUPER)) && ((e->key >= 32 && e->key < KEY_LEFT) || (ahead.n && (e->key == KEY_ENTER || e->key == KEY_BACKSPACE))));
    if (!words || ahead.n > 4000) return false;
    if (e->type == EV_KEY && !ahead.n && !ahead_due && e->key == asked_by) return again = true;
    Event k = *e;
    k.text = e->text ? xstrdup(e->text) : NULL;
    vec_push(&ahead, k);
    return true;
}
static void here_now(int email, bool ok, void *user) {
    if ((int)(intptr_t)user != want.serial) return;
    if (!want.then) { ahead_drop(); return; }
    WhenHere then = want.then;
    want.then = NULL;
    toasts_gone(loading_shown);
    const int before = app.composers.n;
    then(email, ok, want.what, want.beside);
    if (app.composers.n > before) ahead_due = true, loop_timer(.08, ahead_in, (void *)(intptr_t)app.composers.v[app.composers.n - 1]->num); // first it stands there and has the keyboard
    else ahead_drop();
}
static void here_late(int email, bool ok, void *user) { // nothing may jump up in front of somebody who has gone on
    bool moved = want.beside ? !letter_has_window(email) : app.view != want.view || app.query.box != want.box || app.query.label != want.label || app.cursor != want.cursor || app.thread != want.thread;
    // He writes something else by now. Not so if the keyboard was in a field when he asked for this, and nothing has been pressed since
    moved |= !want.beside && app.ui && ((ui_typing(app.ui) && !(want.typing && want.presses == presses)) || app.palette_open || app.settings_open);
    if ((int)(intptr_t)user == want.serial && (moved || app.locked || !app.ui)) want.then = NULL, toasts_gone(loading_shown);
    here_now(email, ok, user);
}
static bool asking; // inside of mail_when_here: what comes now comes at once
static void here_any(int email, bool ok, void *user) { (asking ? here_now : here_late)(email, ok, user); }
void when_here(int email, int what, WhenHere then) {
    ahead_drop();
    turned = false;
    asked_by = pressed_key;
    want = (typeof(want)){.serial = want.serial + 1, .what = what, .box = app.query.box, .label = app.query.label, .cursor = app.cursor, .thread = app.thread,
                          .email = email, .then = then, .beside = app_lent(), .typing = app.ui && ui_typing(app.ui), .presses = presses, .view = app.view};
    asking = true;
    mail_when_here(email, here_any, (void *)(intptr_t)want.serial);
    asking = false;
    if (want.then && app.ui) toasts_gone(loading_shown), ui_toast(app.ui, tr("Loading the letter"), NULL, loading_shown, NULL);
}
void compose_there(Draft *d, bool beside) { // without a window at hand compose_open gives the letter one of its own
    UI *ui = app.ui;
    if (beside) app.ui = NULL;
    Composer *c = compose_open(d);
    app.ui = ui;
    if (!beside || c->win) return;
    if (app_lent()) main_in_front(); // it was being written there already
    else app_raise(NULL);
}

static void open_as_letter(int thread);
static void draft_here(int email, bool ok, int what, bool beside) {
    (void)what;
    Draft d = {0};
    const Email *e = email_get(email);
    if (ok && draft_from_email(email, &d)) compose_there(&d, beside);
    else if (e) open_as_letter(e->thread); // it says why, and has a button to try again
}
bool opens_to_write(int thread) {
    const Thread *t = thread_get(thread);
    const Email *last = t && t->emails.n ? email_get(t->emails.v[t->emails.n - 1]) : NULL;
    const Mailbox *box = app.query.box > 0 ? box_get(app.query.box) : NULL;
    return last && last->flags & F_DRAFT && (t->emails.n == 1 || (box && box->role == ROLE_DRAFTS));
}
void open_thread(int thread) {
    Thread *t = thread_get(thread);
    if (!t || !t->emails.n) return;
    Email *last = email_get(t->emails.v[t->emails.n - 1]);
    int row = row_of_thread(thread);
    if (row) app.cursor = row;
    if (opens_to_write(thread)) {
        when_here(last->id, 0, draft_here);
        return;
    }
    open_as_letter(thread);
}
static void open_as_letter(int thread) {
    Thread *t = thread_get(thread);
    if (!t || !t->emails.n) return;
    if (want.then) want.then = NULL, toasts_gone(loading_shown); // what was waited for has been left
    Email *last = email_get(t->emails.v[t->emails.n - 1]);
    int row = row_of_thread(thread);
    app.view = VIEW_MAIL;
    if (app.thread != thread && a11y_active() && last && app.ui && !list_will_say(row)) { // not twice
        const Email *e = row && !app.query.threads ? row_email(row) : last;
        a11y_say(arena_printf(&app.ui->frame, tr("%s, from %s"), e->subject && *e->subject ? e->subject : tr("(no subject)"), e->from.n ? sender_name(e) : ""), false);
    }
    app.thread = thread;
    if (row) list_reveal(row);
    if (read_timer) loop_cancel(read_timer), read_timer = 0;
    // Never at once: the letter is seen for a moment with a clean stamp, and the postmark lands on it
    if (cfg.mark_read >= 0 && !(t->flags & F_SEEN)) read_thread_id = thread, read_timer = loop_timer(MAX(.35, cfg.mark_read), read_now, NULL);
    if (app.ui) ui_repaint(app.ui);
}

static bool lent;
static App home; // the main window's, while `app` is lent
static bool meant_main; // from there one went to another mailbox or view: that means the main window
static bool main_up;    // it is only to be seen
static bool meant_list; // the main window's list and letter are others now
static int lent_letter;
void main_wanted(void) { meant_main |= lent; }
void main_in_front(void) { main_up |= lent; }
UI *main_ui(void) { return lent ? home.ui : app.ui; }
bool app_lent(void) { return lent; }
int window_letter(void) { return lent ? lent_letter : 0; }
void window_letter_set(int letter) { if (lent) lent_letter = letter; }

// Every mailbox keeps its place while the program runs: how far it was scrolled, the cursor, the open letter
typedef struct { int box, label; float scroll; int cursor, thread; } Spot;
static Vec(Spot) places;
static Spot *place_of(int box, int label) {
    for (int i = 0; i < places.n; i++) if (places.v[i].box == box && places.v[i].label == label) return &places.v[i];
    return NULL;
}
static void place_keep(void) {
    const App *a = lent ? &home : &app;
    if (a->search[0] || !app.ui) return;
    Spot *p = place_of(a->query.box, a->query.label);
    if (!p) vec_push(&places, ((Spot){.box = a->query.box, .label = a->query.label})), p = &places.v[places.n - 1];
    p->scroll = a->query.filter ? 0 : list_place(), p->cursor = a->cursor, p->thread = a->thread;
}
static void place_take(void) { // what is no longer there cannot be gone back to
    Spot *p = place_of(app.query.box, app.query.label);
    app.cursor = app.thread = 0;
    list_place_set(p ? p->scroll : 0);
    if (!p) return;
    if (p->cursor && list_has(p->cursor)) app.cursor = p->cursor;
    if (p->thread && !shell_single() && row_of_thread(p->thread)) app.thread = p->thread;
}

// Conversations, or single letters: the numbers of the one mean others among the other
void rows_kind(void) {
    if (app.query.threads == cfg.threads) return;
    app.query.threads = cfg.threads;
    app.cursor = 0;
    clear_selection();
    for (int i = 0; i < places.n; i++) places.v[i].cursor = 0;
    list_forget();
    if (app.thread) app.cursor = row_of_thread(app.thread);
}
static void go(int box, int label) {
    rows_kind();
    bool same = app.view == VIEW_MAIL && !app.search[0] && box == app.query.box && label == app.query.label;
    place_keep();
    main_wanted();
    meant_list = true;
    app.view = VIEW_MAIL;
    app.query.box = box;
    app.query.label = label;
    app.query.account = 0;
    app.query.filter = 0;
    app.query.search = NULL;
    app.query.threads = cfg.threads;
    app.search[0] = 0;
    app.searching = false;
    search_home = 0;
    place_take();
    if (same) list_top(); // already there: to the newest
    clear_selection();
    shell_drawer_set(false);
    if (app.ui) ui_repaint(app.ui);
}
void go_box(int box) { go(box, 0); }
void go_label(int label) { go(SMART_ALL_MAIL, label); }

void do_search(const char *q) {
    if (!app.search[0] && q && *q) place_keep(), search_label = app.query.label, search_letter = lent ? home.thread : app.thread;
    if (!app.search[0] && !search_home) search_home = app.query.box;
    bool ends = app.search[0] && !(q && *q);
    main_wanted();
    meant_list = true;
    char text[sizeof app.search];
    snprintf(text, sizeof text, "%s", q ? q : "");
    snprintf(app.search, sizeof app.search, "%s", text);
    app.view = VIEW_MAIL;
    app.query.search = app.search[0] ? app.search : NULL;
    app.query.box = app.search[0] && !search_here ? SMART_ALL_MAIL : search_home ? search_home : app.query.box;
    if (cfg.threads || !app.thread || ends) app.cursor = 0; // of single letters the cursor's is the open one
    if (app.search[0]) app.searching = true, app.query.label = 0;
    else if (ends) app.query.label = search_label, place_take();
    clear_selection();
    if (app.ui) ui_repaint(app.ui);
}

// ── Names and icons ─────────────────────────────────────────────
Icon role_icon(Role r) {
    switch (r) {
    case ROLE_INBOX: return IC_INBOX;
    case ROLE_ARCHIVE: return IC_ARCHIVE;
    case ROLE_DRAFTS: return IC_DRAFT;
    case ROLE_SENT: return IC_SEND;
    case ROLE_TRASH: return IC_TRASH;
    case ROLE_JUNK: return IC_SPAM;
    case ROLE_SNOOZED: return IC_SNOOZE;
    case ROLE_SCHEDULED: return IC_CLOCK;
    case ROLE_TEMPLATES: return IC_TEMPLATE;
    default: return IC_FOLDER;
    }
}
static const struct { int id; const char *name; Icon icon; } smart[] = {
    {SMART_ALL_INBOXES, "All inboxes", IC_INBOX}, {SMART_UNREAD, "Unread", IC_UNREAD}, {SMART_STARRED, "Starred", IC_STAR},
    {SMART_TODAY, "Today", IC_SUN}, {SMART_ATTACHMENTS, "Attachments", IC_ATTACH}, {SMART_ALL_MAIL, "All mail", IC_ARCHIVE},
};
const char *sharer_name(const Account *a) {
    static char out[200];
    if (!a) return "";
    const char *name = a->name && *a->name ? a->name : a->email ? a->email : "", *at = strchr(name, '@');
    const Contact *c = contact_by_email(at ? name : a->email);
    if (c && c->name && *c->name) name = c->name, at = NULL;
    snprintf(out, sizeof out, "%.*s", at ? (int)(at - name) : (int)strlen(name), name); // some servers name an account by its address
    return out;
}
const char *role_title(Role role) {
    static const char *const roles[] = {[ROLE_INBOX] = "Inbox", [ROLE_ARCHIVE] = "Archive", [ROLE_DRAFTS] = "Drafts", [ROLE_SENT] = "Sent",
        [ROLE_TRASH] = "Trash", [ROLE_JUNK] = "Spam", [ROLE_SNOOZED] = "Snoozed", [ROLE_SCHEDULED] = "Scheduled", [ROLE_TEMPLATES] = "Templates"};
    return role > ROLE_NONE && role < COUNT(roles) ? tr(roles[role]) : NULL;
}
const char *box_title(int box) {
    if (box > 0) {
        Mailbox *b = box_get(box);
        if (!b) return "";
        return role_title(b->role) ? role_title(b->role) : b->name;
    }
    for (int i = 0; i < COUNT(smart); i++) if (smart[i].id == box) return tr(smart[i].name);
    for (int i = 0; i < saved_count(); i++) {
        const char *q;
        int id;
        const char *name = saved_at(i, &q, &id);
        if (id == box) return name;
    }
    return "";
}
Icon box_icon(int box) {
    Mailbox *b = box > 0 ? box_get(box) : NULL;
    if (b) return role_icon(b->role);
    for (int i = 0; i < COUNT(smart); i++) if (smart[i].id == box) return smart[i].icon;
    return IC_SEARCH;
}
int box_unread(int box) {
    Mailbox *b = box > 0 ? box_get(box) : NULL;
    return b ? b->unread : box < 0 ? smart_unread(box) : 0;
}
Icon file_icon(const char *type, const char *name) {
    static const struct { const char *ext; Icon icon; } exts[] = {
        {".pdf", IC_FILE_PDF}, {".zip", IC_FILE_ZIP}, {".7z", IC_FILE_ZIP}, {".rar", IC_FILE_ZIP}, {".gz", IC_FILE_ZIP}, {".xz", IC_FILE_ZIP},
        {".tar", IC_FILE_ZIP}, {".xls", IC_FILE_SHEET}, {".xlsx", IC_FILE_SHEET}, {".ods", IC_FILE_SHEET}, {".csv", IC_FILE_SHEET},
        {".doc", IC_FILE_TEXT}, {".docx", IC_FILE_TEXT}, {".odt", IC_FILE_TEXT}, {".rtf", IC_FILE_TEXT}, {".txt", IC_FILE_TEXT}, {".md", IC_FILE_TEXT},
        {".c", IC_FILE_CODE}, {".h", IC_FILE_CODE}, {".py", IC_FILE_CODE}, {".js", IC_FILE_CODE}, {".json", IC_FILE_CODE}, {".html", IC_FILE_CODE},
        {".ics", IC_CALENDAR}, {".vcf", IC_PERSON}, {".eml", IC_INBOX}, {".msg", IC_INBOX}, {".patch", IC_FILE_CODE}, {".diff", IC_FILE_CODE},
        {".png", IC_FILE_IMAGE}, {".jpg", IC_FILE_IMAGE}, {".jpeg", IC_FILE_IMAGE}, {".webp", IC_FILE_IMAGE}, {".gif", IC_FILE_IMAGE},
    };
    if (type) {
        if (str_istarts(type, "image/")) return IC_FILE_IMAGE;
        if (str_istarts(type, "audio/")) return IC_FILE_AUDIO;
        if (str_istarts(type, "video/")) return IC_FILE_VIDEO;
        if (str_ieq(type, "application/pdf")) return IC_FILE_PDF;
        if (str_ieq(type, "text/calendar")) return IC_CALENDAR;
        if (str_ieq(type, "message/rfc822")) return IC_INBOX;
    }
    const char *dot = name ? strrchr(name, '.') : NULL;
    for (int i = 0; dot && i < COUNT(exts); i++) if (str_ieq(dot, exts[i].ext)) return exts[i].icon;
    return type && str_istarts(type, "text/") ? IC_FILE_TEXT : IC_FILE;
}

// ── Stamps ──────────────────────────────────────────────────────
static void seed_of(const Addr *who, char out[128]) {
    const char *s = who && who->email && *who->email ? who->email : who && who->name ? who->name : "?";
    int i = 0;
    for (; s[i] && i < 127; i++) out[i] = s[i] >= 'A' && s[i] <= 'Z' ? (char)(s[i] + 32) : s[i];
    out[i] = 0;
}
static void stamp_with(Rect r, const Addr *who, float cancel, i64 date, const Image *photo) {
    char seed[128], letters[12] = "";
    seed_of(who, seed);
    if (who) addr_letters(who, letters);
    dl_stamp(app.ui->d, r, seed, letters, cancel, date, photo, app.ui->t->dark);
}
void stamp_view(Rect r, const Addr *who, float cancel, i64 date) {
    const Contact *c = who && who->email ? contact_by_email(who->email) : NULL;
    stamp_with(r, who, cancel, date, c ? c->photo : NULL);
}
void contact_stamp(Rect r, const Addr *who, const Contact *c) { stamp_with(r, who, 0, 0, c ? c->photo : NULL); }

static Image *drawn(int w, int px, float scale, void (*fn)(DrawList *d, float size, const void *arg), const void *arg) {
    DrawList *d = dl_new();
    Target *t = target_new();
    Image *im = image_new(w, px);
    dl_begin(d, (float)w / scale, (float)px / scale, scale);
    fn(d, (float)px / scale, arg);
    memset(im->px, 0, (size_t)w * (size_t)px * 4);
    IRect dmg[4];
    dl_render(d, t, im->px, w, px, w, dmg, 4);
    im->opaque = false;
    target_free(t);
    dl_free(d);
    return im;
}
static void draw_note_stamp(DrawList *d, float size, const void *arg) {
    const Addr *who = arg;
    char seed[128], letters[12] = "";
    seed_of(who, seed);
    addr_letters(who, letters);
    Contact *c = who->email ? contact_by_email(who->email) : NULL;
    float w = size * .82f;
    dl_stamp(d, rect((size - w) / 2, 0, w, size), seed, letters, 0, 0, c ? c->photo : NULL, app_dark());
}
const Image *stamp_image(const Addr *who, int px) {
    static Image *last;
    if (last) image_free(last);
    return last = drawn(px, px, 1, draw_note_stamp, who);
}
static TextStyle drag_style;
static float drag_w;
static void draw_drag(DrawList *d, float size, const void *arg) {
    const Theme *t = app.ui->t;
    Rect r = rect(0, 0, drag_w, size);
    dl_rect(d, r, t->raised | 0xFF000000, 6);
    dl_border(d, r, t->line, 6, 1);
    dl_icon(d, IC_INBOX, 9, (size - 18) / 2, 18, t->text2);
    dl_label(d, drag_style, rect(35, 0, drag_w - 47, size), -1, t->text, arg, -1);
}
Image *drag_image(const char *text) {
    float scale = dl_scale(app.ui->d);
    drag_style = ui_type(app.ui, T_BODY_MED);
    drag_w = MIN(280, ceilf(text_width_l(app.ui->d, drag_style, text, -1)) + 49);
    return drawn((int)ceilf(drag_w * scale), (int)ceilf(36 * scale), scale, draw_drag, text);
}
int accounts_own(void) {
    int n = 0;
    for (int i = 0; i < account_count(); i++) n += !account_at(i)->parent;
    return n;
}
Account *account_first(void) {
    for (int i = 0; i < account_count(); i++) if (!account_at(i)->parent) return account_at(i);
    return NULL;
}
void account_dot(float cx, float cy, u32 color) { dl_circle(app.ui->d, cx, cy, 4, color | 0xFF000000); }

// ── Questions before something is gone ──────────────────────────
static struct { bool open; int kind, id, from; const UI *ui; Vec(int) emails; Vec(u64) places; MayNot stay; bool some; } ask; // kind: 1 empty a mailbox, 2 delete letters, 3 delete a mailbox, 4 delete a label, 5 new files, 6 quit
static void ask_open(int kind, int id) {
    ask.open = true, ask.kind = kind, ask.id = id, ask.ui = app.ui;
    if (app.ui) ui_repaint(app.ui); // it may come from outside: Quit in the tray
}
void ask_empty(int box) {
    if (box_doomed(box)) ask_open(1, box);
    else if (box_unfetched(box) && app.ui) ui_toast(app.ui, tr("The letters in it are still being fetched. Try again in a moment."), NULL, NULL, NULL);
    else box_empty(box), toast_undo(); // all of it lies somewhere else too: nothing is lost, nothing to ask
}
void ask_delete_box(int box) { ask_open(3, box); }
void ask_delete_label(int label) { ask_open(4, label); }
void ask_new_key(void) { ask_open(5, 0); }
bool forms_unsaved(void) { return event_editor_unsaved() || contact_editor_unsaved() || prefs_unfinished() || exports_busy() || loop_asides() || imports_busy() || files_reading(); }
// What is written where the person chose goes on beside the window. On a stick or in a network folder that may take long: it is said as long as it lasts, and then that it is there, or why not
static int saving_timer;
static void saving_look(void *user) {
    saving_timer = 0;
    if (!loop_asides() && !exports_busy()) return;
    const bool hangs = loop_aside_hangs();
    if (hangs && app.ui) ui_toast(app.ui, tr("Still saving. The disk answers slowly."), NULL, NULL, NULL);
    saving_timer = loop_timer(hangs ? 5 : .7, saving_look, user);
}
void saving_watch(void) { if (!saving_timer) saving_timer = loop_timer(.7, saving_look, NULL); }
void ask_quit(void) { ask_open(6, 0); }
static void quit_sure(void *user) { (void)user; app_quit_sure(false); }
void ask_delete(const int *emails, int n, MayNot stay, bool some) {
    ask_open(2, 0);
    ask.stay = stay, ask.some = some;
    ask.from = mailbox_meant();
    ask.emails.n = ask.places.n = 0;
    for (int i = 0; i < n; i++) vec_push(&ask.emails, emails[i]), vec_push(&ask.places, email_place(emails[i]));
}
static const char *doomed_text(int n) { return n == 1 ? tr("1 letter will be deleted for good. This cannot be undone.") : arena_printf(&app.ui->frame, tr("%d letters will be deleted for good. This cannot be undone."), n); }
static void view_question(void) {
    UI *ui = app.ui;
    if (!ask.open || ask.ui != ui) return;
    const char *title = "", *text = "", *yes = "";
    switch (ask.kind) {
    case 1: {
        Mailbox *b = box_get(ask.id);
        if (!b) { ask.open = false; return; }
        title = b->role == ROLE_JUNK ? tr("Empty the spam mailbox?") : tr("Empty the trash?");
        text = doomed_text(box_doomed(ask.id));
        if (box_unfetched(ask.id)) text = arena_printf(&ui->frame, "%s %s", text, tr("The others are still being fetched and stay."));
        yes = tr("Empty");
        break;
    }
    case 2:
        title = ask.emails.n == 1 ? tr("Delete this letter for good?") : arena_printf(&ui->frame, tr("Delete %d letters for good?"), ask.emails.n);
        text = tr("Also on the server. This cannot be undone.");
        if (ask.stay.n) text = arena_printf(&ui->frame, "%s %s", text, stay_text(&ask.stay));
        if (ask.emails.n == 1 && email_get(ask.emails.v[0])) { // another one may be open behind the question, or none
            const Email *e = email_get(ask.emails.v[0]);
            const char *subject = e->subject && *e->subject ? e->subject : tr("(no subject)");
            text = e->from.n ? arena_printf(&ui->frame, "%s\n%s\n%s", subject, sender_name(e), text) : arena_printf(&ui->frame, "%s\n%s", subject, text);
        }
        yes = tr("Delete");
        break;
    case 3: {
        Mailbox *b = box_get(ask.id);
        if (!b) { ask.open = false; return; }
        title = arena_printf(&ui->frame, tr("Delete the mailbox “%s”?"), b->name);
        const int lost = box_lost(ask.id);
        text = lost > 0 ? doomed_text(lost) : !lost && b->total ? tr("The letters in it also lie in other mailboxes and stay there.") : b->total == 1 ? tr("The letter in it will move to the trash.") : b->total ? arena_printf(&ui->frame, tr("The %d letters in it will move to the trash."), b->total) : tr("It is empty.");
        yes = tr("Delete");
        break;
    }
    case 5:
        title = tr("Keep mail in new files?");
        text = tr("The old ones cannot be opened without their key. They are set aside, not deleted. Your mail is fetched from the server again; letters that were still waiting to be sent are not.");
        yes = tr("Use new files");
        break;
    case 6: {
        const bool event = event_editor_unsaved(), contact = contact_editor_unsaved(), only = !app.locked && event + contact + prefs_unfinished() + (exports_busy() + loop_asides() > 0) + (imports_busy() > 0) + files_reading() == 1;
        title = tr("Leave without saving?");
        text = only && event ? tr("What you changed in this event will be lost.") : only && contact ? tr("What you changed in this contact will be lost.") : only && exports_busy() + loop_asides() ? tr("The export is not finished. What was written so far will be thrown away.") : only && imports_busy() ? tr("The import is not finished. Letters that have not reached the server yet will be missing there.") : only && files_reading() ? tr("A file is still being read. Nothing of it has been imported yet.") : tr("What you have not saved will be lost.");
        yes = tr("Leave");
        break;
    }
    default: {
        Label *l = label_get(ask.id);
        if (!l) { ask.open = false; return; }
        title = arena_printf(&ui->frame, tr("Delete the label “%s”?"), l->name);
        text = tr("The letters stay where they are; only the label is taken off.");
        yes = tr("Delete");
    }
    }
    const int said = ui_confirm_ex(ui, ID("question"), &ask.open, title, text, yes, ask.kind == 6 && !app.locked && (event_editor_unsaved() || contact_editor_unsaved() || prefs_unfinished()) ? tr("Keep editing") : NULL, ask.kind != 5);
    if (said && said != 1 && ask.kind == 6 && !app.locked) prefs_unfinished_show();
    if (said != 1) return;
    ask.open = false;
    switch (ask.kind) {
    case 1: box_empty(ask.id); break;
    case 2:
        if (!ask.emails.n) break;
        act_left_alone();
        const int all = ask.emails.n, moved = all - (ask.emails.n = act_still(ask.emails.v, ask.places.v, all)); // the question may have stood for a while: what somebody has moved is not meant
        if (ask.emails.n) act_destroy(ask.emails.v, ask.emails.n, ask.from);
        clear_selection();
        app.cursor = 0;
        app.thread = 0;
        MayNot no = act_left_alone(); // the owner has changed his mind meanwhile
        const bool none = no.n >= ask.emails.n;
        if (!no.n) no = ask.stay; else no.n += ask.stay.n;
        const char *left = moved > 1 ? arena_printf(&ui->frame, tr("%d letters were moved in the meantime and stay."), moved) : moved ? tr("One letter was moved in the meantime and stays.") : NULL;
        const char *done = !ask.emails.n ? NULL : none ? may_not_text(&no) : no.n ? arena_printf(&ui->frame, "%s. %s", tr("Deleted for good"), stay_text(&no)) : tr("Deleted for good");
        ui_toast(ui, !left ? done : !done ? left : arena_printf(&ui->frame, none || no.n ? "%s %s" : "%s. %s", done, left), NULL, NULL, NULL);
        break;
    case 5: mail_start_afresh(); break;
    case 6: loop_post(quit_sure, NULL); break; // not in the middle of a frame
    case 3: box_delete(ask.id); if (app.query.box == ask.id) cmd_run(CMD_GO_INBOX); break;
    case 4: label_delete(ask.id); if (app.query.label == ask.id) cmd_run(CMD_GO_INBOX); break;
    }
}

bool quit_asked(void) { return ask.open && ask.kind == 6; }
void view_quit_question(void) { if (ask.kind == 6) view_question(); }

// ── Pickers: a small searchable list at a place ─────────────────
typedef enum { PICK_NONE, PICK_BOX, PICK_LABEL, PICK_TIME } PickKind;
static struct {
    PickKind kind;
    const UI *ui;                    // the window it belongs to
    bool fresh;                      // opened, not shown yet
    Rect anchor;
    const char *title;
    void (*box_fn)(int box, void *user);
    int account, not_this;           // of mailboxes: whose, and the one that is looked at
    void (*time_fn)(i64 t, void *user);
    void *user;
    Vec(int) emails;                 // for labels
    Buf text;
    int step;                        // Up, Down and Enter are read before the field can take them
    bool enter;
    int at, rows;                    // rows: how many the list had last
    float mx, my;                    // the pointer takes the cursor only when it moves
    int year, month, day;            // the small calendar
    int minutes;
    bool calendar, day_fresh;        // the calendar has just come up: the keyboard goes there
    bool typing;                     // and back to the field, for words
    bool copies;                     // of mailboxes: only those where a copy makes sense
    bool everywhere;                 // and of the other accounts
} pick;

static void pick_open(PickKind kind, Rect anchor, void *user) {
    pick.kind = kind;
    pick.ui = app.ui;
    pick.fresh = true;
    pick.anchor = anchor;
    pick.user = user;
    pick.at = 0;
    pick.rows = kind == PICK_BOX ? 9 : label_count();
    pick.calendar = false;
    pick.text.n = 0;
    if (pick.text.p) pick.text.p[0] = 0;
    pick.mx = app.ui->mx, pick.my = app.ui->my;
    ui_repaint(app.ui);
}
void pick_box(Rect anchor, int account, int not_this, void (*fn)(int box, void *user), void *user) {
    pick_open(PICK_BOX, anchor, user);
    pick.account = account, pick.not_this = not_this;
    pick.box_fn = fn;
    pick.title = tr("Move to"), pick.copies = pick.everywhere = false;
}
void pick_everywhere(void) { pick.everywhere = true; }
void pick_copies(void) { pick.title = tr("Copy to"), pick.copies = true; }
void pick_label(Rect anchor) {
    int *v, n = cmd_targets(CMD_LABEL, &v);
    if (!n) return;
    pick.emails.n = 0;
    for (int i = 0; i < n; i++) vec_push(&pick.emails, v[i]);
    pick_open(PICK_LABEL, anchor, NULL);
}
void pick_time(Rect anchor, const char *title, void (*fn)(i64 t, void *user), void *user) {
    pick_open(PICK_TIME, anchor, user);
    pick.time_fn = fn;
    pick.title = title;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    pick.year = t.tm_year + 1900, pick.month = t.tm_mon, pick.day = 0;
    pick.minutes = 9 * 60;
}

typedef struct { int id; const char *label, *hint; Icon icon; Color dot; int check; float indent; bool head; } PickRow; // head: a name over those that follow, and no choice; check: 0 none, 1 off, 2 on, 3 some
#define ROW_H 32.0f

static void pick_keys(void) {
    UI *ui = app.ui;
    if (ui_key(ui, KEY_DOWN, 0)) pick.step = 1;
    if (ui_key(ui, KEY_UP, 0)) pick.step = -1;
    if (ui_key(ui, KEY_ENTER, 0)) pick.enter = true;
}
// The list under the field; returns the index of the chosen row, or -1
static int pick_rows(Rect r, const PickRow *rows, int n) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    bool moved = ui->mx != pick.mx || ui->my != pick.my;
    pick.mx = ui->mx, pick.my = ui->my;
    pick_keys();
    if (pick.step && n) {
        for (int i = 0; i < n; i++) if (pick.at = (pick.at + pick.step + n) % n, !rows[pick.at].head) break;
        ui_scroll_to(ui, ID("pick rows"), (float)pick.at * ROW_H, ROW_H);
    }
    if (n && pick.at < n - 1 && rows[CLAMP(pick.at, 0, n - 1)].head) pick.at++;
    if (pick.rows != n) pick.rows = n, ui_repaint(ui);
    int chosen = pick.enter && n ? CLAMP(pick.at, 0, n - 1) : -1;
    Id field = ID("pick field");
    Scroll s = ui_scroll_begin(ui, ID("pick rows"), r, (float)n * ROW_H);
    for (int i = 0; i < n; i++) {
        const PickRow *row = &rows[i];
        Rect line = rect(r.x, r.y + (float)i * ROW_H - *s.offset, r.w, ROW_H);
        if (line.y > r.y + r.h || line.y + ROW_H < r.y) continue;
        Id id = ID("pick %d %d", pick.kind, row->id);
        if (row->head) {
            ui_access(ui, id, line, "heading", row->label, NULL);
            if (i) dl_rect(ui->d, rect(line.x, line.y + 3, line.w, 1), t->line, 0);
            dl_circle(ui->d, line.x + 17, line.y + ROW_H / 2 + 2, 4.5f, row->dot);
            ui_text(ui, rect(line.x + 34, line.y + 4, line.w - 44, ROW_H - 4), T_SMALL, t->text2, -1, row->label);
            continue;
        }
        Hit h = ui_hit(ui, id, line);
        ui_access(ui, id, line, "menuitem", row->label, row->hint);
        if (row->check) ui_access_hint(ui, id, row->check == 1 ? tr("Off") : tr("On"));
        if (h.hover && moved) pick.at = i;
        if (h.clicked) chosen = i;
        if (pick.at == i) ui_access_active(ui, field, id); // the field has the keyboard, but this is what Enter takes
        if (pick.at == i) dl_rect(ui->d, line, t->hover, 6);
        float x = line.x + 8 + row->indent;
        if (row->check) {
            Rect box = rect(x, line.y + 8, 16, 16);
            if (row->check > 1) {
                dl_rect(ui->d, box, t->accent, 4);
                dl_icon(ui->d, row->check == 2 ? IC_CHECK : IC_MINUS, x + 1, line.y + 9, 14, t->on_accent);
            } else dl_border(ui->d, box, t->text3, 4, 1.5f);
            x += 24;
        }
        if (row->dot) {
            dl_circle(ui->d, x + 5, line.y + ROW_H / 2, 4.5f, row->dot);
            x += 18;
        } else if (row->icon) {
            dl_icon(ui->d, row->icon, x, line.y + 7, 18, t->text2);
            x += 26;
        }
        float right = line.x + line.w - 10;
        if (row->hint) {
            float w = MIN(text_width_l(ui->d, ui_type(ui, T_SMALL), row->hint, -1), line.w * .45f);
            ui_text(ui, rect(right - w - 1, line.y, w + 1, ROW_H), T_SMALL, t->text2, 1, row->hint);
            right -= w + 12;
        }
        ui_text(ui, rect(x, line.y, right - x, ROW_H), T_BODY, t->text, -1, row->label);
    }
    ui_scroll_end(ui, &s);
    return chosen;
}
static bool pick_escaped;
static const char *pick_field(Rect r, const char *placeholder) {
    UI *ui = app.ui;
    Id id = ID("pick field");
    if (pick.fresh || pick.typing) ui_focus(ui, id), pick.typing = false;
    pick_keys();
    int f = ui_field(ui, id, r, &pick.text, (FieldOpt){.placeholder = placeholder, .icon = IC_SEARCH});
    if (f & FIELD_CHANGED) pick.at = 0;
    pick_escaped = f & FIELD_ESC;
    return pick.text.n ? pick.text.p : "";
}
static void pick_close(void) {
    UI *ui = app.ui;
    ui_popup_close(ui, ID("picker"));
    pick.kind = PICK_NONE;
}

typedef Vec(PickRow) PickRows;
typedef struct { int id, score; } Found;
static int by_score(const void *a, const void *b) { return ((const Found *)b)->score - ((const Found *)a)->score; }

// May letters go into this one? In another account only where they come to stay: archive, trash and spam each account has for itself, but an archive that is chosen under its account's name is meant
static bool pick_takes(const Mailbox *b, bool foreign) {
    const Account *whose = account_get(b->account);
    const bool own = !pick.account || b->account == pick.account;
    if (!own && !pick.everywhere) return false;
    if (b->role == ROLE_SNOOZED || b->role == ROLE_SCHEDULED || (whose && whose->parent && !b->may_add) || (whose && whose->readonly)) return false;
    if ((pick.copies || !own) && (b->role == ROLE_JUNK || b->role == ROLE_TRASH)) return false;
    return !((foreign || !own) && (b->role == ROLE_DRAFTS || (foreign && b->role == ROLE_SENT)));
}
static const char *account_title(const Account *a) { return a->parent ? arena_printf(&app.ui->frame, tr("Shared by %s"), sharer_name(a)) : a->name && *a->name ? a->name : a->email; }
// Mailboxes of the account the letters are in, as a tree, and then those of the others; as a ranked list while typing
static void view_pick_box(Rect r) {
    UI *ui = app.ui;
    const char *q = pick_field(cut_top(&r, 36), pick.title);
    cut_top(&r, 8);
    const int account = pick.account;
    const Account *whose = account_get(account);
    const bool theirs = whose && whose->parent;
    PickRows rows = {0};
    // What others wrote belongs neither to Drafts nor to Sent, and the first row is a mere Enter away. Whoever types the name gets them
    int *v, n = targets(&v);
    bool foreign = !*q;
    for (int i = 0; i < n && foreign; i++) { const Email *e = email_get(v[i]); foreign = !e || (!(e->flags & F_DRAFT) && !(e->from.n && reader_is_me(e->from.v[0].email))); }
    if (!*q) {
        for (int a = -1; a < (pick.everywhere && account ? account_count() : 0); a++) { // its own first, without a name: that is where they lie
            const Account *of = a < 0 ? NULL : account_at(a);
            if (of && of->id == account) continue;
            const int before = rows.n;
            for (int i = 0; i < box_count(); i++) {
                Mailbox *b = box_at(i);
                if ((account && b->account != (of ? of->id : account)) || b->id == pick.not_this || !pick_takes(b, foreign)) continue;
                if (of && rows.n == before) vec_push(&rows, ((PickRow){.id = -2 - a, .label = account_title(of), .dot = ink_shown(of->color), .head = true}));
                int depth = 0;
                for (Mailbox *up = b; up && up->parent && depth < 6; depth++) up = box_get(up->parent);
                vec_push(&rows, ((PickRow){b->id, box_title(b->id), NULL, box_icon(b->id), 0, 0, (float)depth * 16, false}));
            }
        }
    } else {
        Vec(Found) found = {0};
        for (int i = 0; i < box_count(); i++) {
            Mailbox *b = box_at(i);
            if (!pick_takes(b, false)) continue;
            int s = fuzzy(q, box_title(b->id));
            if (s) vec_push(&found, ((Found){b->id, s * 2 + (b->account == account)}));
        }
        if (found.n) qsort(found.v, (size_t)found.n, sizeof *found.v, by_score);
        for (int i = 0; i < found.n; i++) {
            Mailbox *b = box_get(found.v[i].id), *up = box_get(b->parent);
            const Account *of = account && b->account != account ? account_get(b->account) : NULL;
            vec_push(&rows, ((PickRow){b->id, box_title(b->id), of ? account_title(of) : up ? up->name : NULL, box_icon(b->id), 0, 0, 0, false}));
        }
        vec_free(&found);
        if (!theirs) vec_push(&rows, ((PickRow){-1, arena_printf(&ui->frame, tr("Create “%s”"), q), NULL, IC_PLUS, 0, 0, 0, false})); // only its owner would see it
    }
    if (!rows.n) ui_text(ui, rect(r.x + 8, r.y, r.w - 16, ROW_H), T_BODY, ui->t->text2, -1, tr("Nothing found"));
    int c = pick_rows(r, rows.v, rows.n);
    if (c >= 0) {
        int id = rows.v[c].id;
        if (id < 0) id = account || account_count() ? box_create(account ? account : account_at(0)->id, q, 0) : 0;
        void (*fn)(int, void *) = pick.box_fn;
        pick_close();
        if (id && fn) fn(id, pick.user);
    }
    vec_free(&rows);
}

static void view_pick_label(Rect r) {
    UI *ui = app.ui;
    const char *q = pick_field(cut_top(&r, 36), tr("Label"));
    cut_top(&r, 8);
    PickRows rows = {0};
    bool exact = false;
    for (int i = 0; i < label_count(); i++) {
        Label *l = label_at(i);
        if (*q && !fuzzy(q, l->name)) continue;
        exact |= str_ieq(q, l->name);
        int with = 0;
        for (int k = 0; k < pick.emails.n; k++) {
            Email *e = email_get(pick.emails.v[k]);
            for (int j = 0; e && j < e->labels.n; j++) with += e->labels.v[j] == l->id;
        }
        vec_push(&rows, ((PickRow){l->id, l->name, NULL, 0, l->color | 0xFF000000, !with ? 1 : with >= pick.emails.n ? 2 : 3, 0}));
    }
    if (*q && !exact) vec_push(&rows, ((PickRow){-1, arena_printf(&ui->frame, tr("Create “%s”"), q), NULL, IC_PLUS, 0, 0, 0}));
    if (!rows.n) ui_text(ui, rect(r.x + 8, r.y, r.w - 16, ROW_H), T_BODY, ui->t->text2, -1, tr("Type a name to make a label"));
    int c = pick_rows(r, rows.v, rows.n);
    if (c >= 0) {
        int id = rows.v[c].id;
        bool on = rows.v[c].check != 2;
        if (id < 0) {
            static const u32 inks[] = {0xC8385A, 0x2C5F93, 0x23806B, 0xB9791F, 0x7B4A8E, 0x50677F, 0xA94F35, 0x5E7A32};
            id = label_create(q, inks[label_count() % COUNT(inks)]);
        }
        act_left_alone();
        act_label(pick.emails.v, pick.emails.n, id, on);
        const MayNot no = act_left_alone();
        if (no.n) ui_toast(ui, may_not_text(&no), NULL, NULL, NULL);
        a11y_say(arena_printf(&ui->frame, "%s: %s", label_get(id) ? label_get(id)->name : "", on ? tr("On") : tr("Off")), false);
        pick.text.n = 0;
        if (pick.text.p) pick.text.p[0] = 0;
    }
    vec_free(&rows);
}

// ── Times ───────────────────────────────────────────────────────
static i64 at_time(struct tm day, int add_days, int hour, int minute) {
    day.tm_mday += add_days;
    day.tm_hour = hour, day.tm_min = minute, day.tm_sec = 0, day.tm_isdst = -1;
    return mktime(&day);
}
static int time_choices(PickRow *rows, i64 *when, int max) {
    UI *ui = app.ui;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    int n = 0, to_monday = (8 - t.tm_wday) % 7 ? (8 - t.tm_wday) % 7 : 7;
#define CHOICE(name, ic, w) if (n < max) when[n] = (w), rows[n] = (PickRow){n + 1, tr(name), NULL, ic, 0, 0, 0}, n++
    if (t.tm_hour < 5) { CHOICE("This morning", IC_SUN, at_time(t, 0, 8, 0)); }
    else if (t.tm_hour < 15) { CHOICE("Later today", IC_CLOCK, at_time(t, 0, t.tm_hour + 3, 0)); }
    if (t.tm_hour >= 5 && t.tm_hour < 17) { CHOICE("This evening", IC_MOON, at_time(t, 0, 19, 0)); }
    CHOICE("Tomorrow", IC_SUN, at_time(t, 1, 8, 0));
    if (t.tm_wday >= 1 && t.tm_wday <= 4) { CHOICE("This weekend", IC_CALENDAR, at_time(t, 6 - t.tm_wday, 9, 0)); }
    if (to_monday > 1) { CHOICE("Next week", IC_CALENDAR, at_time(t, to_monday, 8, 0)); }
    CHOICE("In a month", IC_CALENDAR, at_time(t, 30, 8, 0));
#undef CHOICE
    for (int i = 0; i < n; i++) {
        char clock[24];
        time_t w = (time_t)when[i];
        struct tm day;
        localtime_r(&w, &day);
        time_clock(clock, sizeof clock, when[i]);
        rows[i].hint = day.tm_yday == t.tm_yday && day.tm_year == t.tm_year ? arena_printf(&ui->frame, "%s", clock)
            : when[i] - (i64)now < 7 * 86400 ? arena_printf(&ui->frame, "%s %s", tr_weekday(day.tm_wday, true), clock)
            : arena_printf(&ui->frame, "%d %s", day.tm_mday, tr_month(day.tm_mon, true));
    }
    return n;
}

// "tue 8am", "3 jan", "in 2 hours": when that is, or 0. A day alone means its morning, a time alone the next one there is
static i64 said_time(const char *s) {
    Said w;
    i64 now = (i64)time(NULL);
    if (!words_when(s, now, NULL, &w)) return 0;
    int minute = w.has_time ? w.from : 8 * 60;
    Day day = w.has_date ? w.date : day_of(now, NULL, NULL);
    i64 t = day_at(day, minute, NULL);
    if (t <= now && !w.has_date) t = day_at(day + 1, minute, NULL);
    return t > now ? t : 0;
}
static i64 chosen_day(void) {
    struct tm d = {.tm_year = pick.year - 1900, .tm_mon = pick.month, .tm_mday = pick.day, .tm_hour = pick.minutes / 60, .tm_min = pick.minutes % 60, .tm_isdst = -1};
    return mktime(&d);
}
static void day_move(int days, int months) { // never before today
    struct tm d = {.tm_year = pick.year - 1900, .tm_mon = pick.month + months, .tm_mday = 1, .tm_hour = 12, .tm_isdst = -1};
    struct tm last = {.tm_year = d.tm_year, .tm_mon = d.tm_mon + 1, .tm_mday = 0, .tm_hour = 12, .tm_isdst = -1};
    mktime(&last);
    d.tm_mday = MIN(MAX(pick.day, 1), last.tm_mday) + days; // a month on from the 31st is the 30th, or the 28th
    time_t t = mktime(&d), now = time(NULL);
    if (t < now) {
        localtime_r(&now, &d);
        d.tm_hour = 12, d.tm_isdst = -1;
        t = mktime(&d);
    }
    localtime_r(&t, &d);
    pick.year = d.tm_year + 1900, pick.month = d.tm_mon, pick.day = d.tm_mday;
    ui_repaint(app.ui);
}
static int weeks_shown(void) {
    struct tm first = {.tm_year = pick.year - 1900, .tm_mon = pick.month, .tm_mday = 1, .tm_hour = 12, .tm_isdst = -1};
    struct tm last = {.tm_year = pick.year - 1900, .tm_mon = pick.month + 1, .tm_mday = 0, .tm_hour = 12, .tm_isdst = -1};
    mktime(&first);
    mktime(&last);
    return ((cfg.week_monday ? (first.tm_wday + 6) % 7 : first.tm_wday) + last.tm_mday + 6) / 7;
}
static void small_calendar(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    time_t now = time(NULL);
    struct tm today;
    localtime_r(&now, &today);
    Rect head = cut_top(&r, 32);
    ui_textf(ui, rect(head.x + 8, head.y, head.w - 80, 32), T_BODY_MED, t->text, -1, "%s %d", tr_month(pick.month, false), pick.year);
    bool past = pick.year == today.tm_year + 1900 && pick.month == today.tm_mon;
    if (ui_icon_button(ui, ID("month before"), rect(head.x + head.w - 64, head.y, 32, 32), IC_CHEVRON_LEFT, tr("Previous month"), past ? BTN_DISABLED : 0) && !past)
        if (--pick.month < 0) pick.month = 11, pick.year--;
    if (ui_icon_button(ui, ID("month after"), rect(head.x + head.w - 32, head.y, 32, 32), IC_CHEVRON_RIGHT, tr("Next month"), 0))
        if (++pick.month > 11) pick.month = 0, pick.year++;
    struct tm first = {.tm_year = pick.year - 1900, .tm_mon = pick.month, .tm_mday = 1, .tm_hour = 12, .tm_isdst = -1};
    mktime(&first);
    int lead = cfg.week_monday ? (first.tm_wday + 6) % 7 : first.tm_wday;
    struct tm last = {.tm_year = pick.year - 1900, .tm_mon = pick.month + 1, .tm_mday = 0, .tm_hour = 12, .tm_isdst = -1};
    mktime(&last);
    float cw = r.w / 7, ch = 30;
    // One stop of the Tab key for all days; the arrows walk among them
    Id days = ID("days");
    Rect grid = rect(r.x, r.y + 24, r.w, ch * (float)weeks_shown());
    ui_focusable(ui, days, grid);
    if (pick.day_fresh) ui_focus(ui, days), pick.day_fresh = false;
    if (ui_has_focus(ui, days)) {
        static const struct { int key, days, months; } moves[] = {{KEY_LEFT, -1, 0}, {KEY_RIGHT, 1, 0}, {KEY_UP, -7, 0}, {KEY_DOWN, 7, 0}, {KEY_PGUP, 0, -1}, {KEY_PGDN, 0, 1}};
        for (int i = 0; i < COUNT(moves); i++) if (ui_key(ui, moves[i].key, 0)) { day_move(moves[i].days, moves[i].months); return; }
        if (ui_key(ui, KEY_ENTER, 0)) pick.enter = true;
    }
    char said[96] = "";
    if (pick.day) time_day(said, sizeof said, chosen_day());
    ui_access(ui, days, grid, "grid", tr("Day"), said);
    for (int i = 0; i < 7; i++) {
        const char *name = tr_weekday((i + (cfg.week_monday ? 1 : 0)) % 7, true);
        ui_text(ui, rect(r.x + cw * (float)i, r.y, cw, 24), T_TINY, t->text2, 0, name);
    }
    for (int day = 1; day <= last.tm_mday; day++) {
        int cell = lead + day - 1;
        Rect c = rect(r.x + cw * (float)(cell % 7) + (cw - 30) / 2, r.y + 24 + ch * (float)(cell / 7), 30, ch);
        bool is_today = past && day == today.tm_mday, gone = past && day < today.tm_mday;
        if (!gone) {
            Id id = ID("day %d", day);
            Hit h = ui_hit(ui, id, c);
            ui_access(ui, id, c, "button", arena_printf(&ui->frame, "%d %s", day, tr_month(pick.month, false)), NULL);
            if (h.clicked) pick.day = day;
            if (pick.day == day) ui_access_active(ui, days, id);
            if (pick.day == day) dl_rect(ui->d, c, t->accent, 6);
            if (pick.day == day && ui_focus_visible(ui, days)) ui_focus_ring(ui, inset(c, -2, -2), 8);
            else if (h.hover) dl_rect(ui->d, c, t->hover, 6);
        }
        ui_textf(ui, c, is_today || pick.day == day ? T_BODY_MED : T_BODY, pick.day == day ? t->on_accent : gone ? with_alpha(t->text3, .6f) : t->text, 0, "%d", day);
        if (is_today && pick.day != day) dl_rect(ui->d, rect(c.x + 9, c.y + c.h - 5, 12, 2), t->accent_line, 1);
    }
}
static void view_pick_time(Rect r) {
    UI *ui = app.ui;
    const Theme *t = ui->t;
    if (pick.calendar) { // words begun here belong into the field
        int events;
        const Event *e = ui_events(ui, &events);
        for (int i = 0; i < events && pick.calendar; i++) {
            if (e[i].type != EV_TEXT || !e[i].text || !e[i].text[0] || e[i].text[0] == ' ') continue;
            pick.calendar = false, pick.typing = true;
            pick.text.n = 0;
        }
    }
    Rect head = cut_top(&r, pick.calendar ? 32 : 36);
    const char *q = pick.calendar ? "" : pick_field(head, pick.title);
    if (pick.calendar) ui_text(ui, rect(head.x + 8, head.y, head.w - 48, 32), T_BODY_MED, t->text, -1, pick.title);
    else cut_top(&r, 8);
    i64 when[8], chosen = 0;
    PickRow rows[9];
    int n = time_choices(rows, when, 7);
    rows[n] = (PickRow){100, tr("Pick a date"), NULL, IC_CALENDAR, 0, 0, 0};
    if (!pick.calendar && *q) { // nothing that was not typed can be taken by mistake
        i64 t0 = said_time(q);
        char clock[24], day[64];
        if (t0) {
            time_clock(clock, sizeof clock, t0);
            Day d = day_of(t0, NULL, NULL);
            int year, now_year;
            day_split(d, &year, &(int){0}, &(int){0}), day_split(day_of((i64)time(NULL), NULL, NULL), &now_year, &(int){0}, &(int){0});
            if (year == now_year) day_text_long(day, sizeof day, d);
            else day_text(day, sizeof day, d, true); // that one says the year
            rows[0] = (PickRow){101, arena_printf(&ui->frame, "%s", day), arena_printf(&ui->frame, "%s", clock), IC_CLOCK, 0, 0, 0};
            if (pick_rows(r, rows, 1) == 0) chosen = t0;
        } else {
            pick_keys(), pick.enter = false;
            Rect hint = rect(r.x + 8, r.y, r.w - 16, ROW_H);
            const char *say = tr("Write a day or a time, like “tue 8am”");
            ui_text(ui, hint, T_BODY, t->text2, -1, say);
            ui_access(ui, ID("pick hint"), hint, "label", say, NULL);
        }
    } else if (!pick.calendar) {
        int c = pick_rows(r, rows, n + 1);
        if (c == n) { // tomorrow stands there already: often it is a few steps from that
            time_t now = time(NULL);
            struct tm d;
            localtime_r(&now, &d);
            pick.year = d.tm_year + 1900, pick.month = d.tm_mon, pick.day = d.tm_mday;
            day_move(1, 0);
            pick.calendar = pick.day_fresh = true, pick.enter = false;
        }
        else if (c >= 0) chosen = when[c];
    } else {
        if (ui_icon_button(ui, ID("times back"), rect(head.x + head.w - 32, head.y, 32, 32), IC_CLOSE, tr("Back"), 0)) pick.calendar = false;
        small_calendar(cut_top(&r, 32 + 24 + 30 * (float)weeks_shown()));
        cut_top(&r, 8);
        // The hour: the times people mean, and half-hour steps in between
        Rect line = cut_top(&r, 36);
        char clock[24];
        time_minutes(clock, sizeof clock, pick.minutes);
        if (ui_icon_button(ui, ID("earlier"), rect(line.x, line.y + 2, 32, 32), IC_MINUS, tr("Earlier"), 0)) pick.minutes = (pick.minutes + 1410) % 1440;
        const float clock_w = ui_line(ui, 64);
        ui_text(ui, rect(line.x + 32, line.y, clock_w, 36), T_BODY_MED, t->text, 0, clock);
        if (ui_icon_button(ui, ID("later"), rect(line.x + 32 + clock_w, line.y + 2, 32, 32), IC_PLUS, tr("Later"), 0)) pick.minutes = (pick.minutes + 30) % 1440;
        bool ok = pick.day && chosen_day() > (i64)time(NULL);
        if (ui_button(ui, ID("time ok"), rect(line.x + line.w - 104, line.y, 104, 36), IC_NONE, tr("Choose"), BTN_PRIMARY | (ok ? 0 : BTN_DISABLED)) || pick.enter) if (ok) chosen = chosen_day();
    }
    if (chosen) {
        void (*fn)(i64, void *) = pick.time_fn;
        pick_close();
        if (fn) fn(chosen, pick.user);
    }
}

void view_pickers(void) {
    UI *ui = app.ui;
    view_question();
    if (!pick.kind || pick.ui != ui) return;
    bool gone = pick.kind == PICK_LABEL ? pick.emails.n > 0 : !app.settings_open && held_gone(); // the letters it was opened for
    for (int i = 0; pick.kind == PICK_LABEL && i < pick.emails.n; i++) gone &= !email_get(pick.emails.v[i]);
    if (gone || !account_count()) { pick_close(); return; }
    Id id = ID("picker");
    if (pick.fresh) ui_popup_open(ui, id, pick.anchor), a11y_say(pick.kind == PICK_LABEL ? tr("Label") : pick.title, false);
    float h = 8 + 36 + 8 + (float)CLAMP(pick.rows, 1, pick.kind == PICK_BOX && pick.everywhere ? 12 : 9) * ROW_H + 8;
    if (pick.kind == PICK_TIME) {
        PickRow rows[8];
        i64 when[8];
        h = pick.calendar ? 8 + 32 + 56 + 30 * (float)weeks_shown() + 8 + 36 + 8 : 8 + 36 + 8 + (float)(pick.text.n ? 1 : time_choices(rows, when, 7) + 1) * ROW_H + 8;
    }
    Rect body;
    if (!ui_popup_begin(ui, id, pick.kind == PICK_TIME ? 288 : 300, h, &body)) { pick.kind = PICK_NONE; return; }
    Rect r = inset(body, 8, 8);
    pick.step = 0, pick.enter = false;
    switch (pick.kind) {
    case PICK_BOX: view_pick_box(r); break;
    case PICK_LABEL: view_pick_label(r); break;
    default: view_pick_time(r); break;
    }
    pick.fresh = false;
    ui_popup_end(ui);
    if (pick_escaped) pick_close();
    pick_escaped = false;
}

// ── Files from another program ──────────────────────────────────
const char *letters_said(int n, int box, bool done) {
    static char text[400]; // there may be no window
    const char *where = box_title(box);
    if (n < 0) snprintf(text, sizeof text, done ? tr("Imported letters into %s") : tr("Importing letters into %s"), where);
    else if (n == 1) snprintf(text, sizeof text, done ? tr("Imported 1 letter into %s") : tr("Importing 1 letter into %s"), where);
    else snprintf(text, sizeof text, done ? tr("Imported %d letters into %s") : tr("Importing %d letters into %s"), n, where);
    return text;
}
// What is said of the files that did not come in, while others did: each by its name, as long as they are few
void file_not_in(Buf *all, int files, const char *path, const char *err) {
    const char *name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    if (files < 2) { all->n = 0; buf_str(all, err); return; }
    if (all->n > 600) { if (!str_ends(all->p, "…")) buf_str(all, " …"); return; }
    buf_fmt(all, "%s“%.80s”: %s", all->n ? " " : "", name, err);
}
typedef struct { char **paths; void **read; int n; FilesFn then; void *user; bool demo, own; int calendar, people; } Reads; // what stood here when it was asked for, and where new events and contacts went then; calendar -1: nowhere
static Vec(Reads *) reads; // the first one is being read
static int reads_told;
static bool is_dates(const char *path) { return str_ends(path, ".ics"); }
static bool is_msg(const char *path) { return str_ends(path, ".msg"); }
static bool is_letters(const char *path) { return str_ends(path, ".eml") || str_ends(path, ".mbox") || is_msg(path); }
static bool is_boxed(const char *path) { return is_dates(path) || contacts_file(path) || is_msg(path); }
enum { READS_KEY = 0x499 };  // of the message
static void reads_tell(void *user) { // it takes longer than a moment
    (void)user;
    reads_told = 0;
    if (app.ui && reads.n) ui_toast_progress(app.ui, READS_KEY, tr("Reading the file"), -1);
}
static int meant_for;
int files_calendar(void) { return meant_for ? meant_for : cal_default(); }
static void reads_run(void *user) {
    Reads *r = user;
    for (int i = 0; i < r->n; i++) r->read[i] = is_dates(r->paths[i]) ? cal_read(r->paths[i]) : contacts_file(r->paths[i]) ? contacts_bring_read(r->paths[i]) : is_msg(r->paths[i]) ? mail_import_read(r->paths[i]) : NULL;
}
static void reads_done(void *user);
static void reads_end(void *user);
static bool reads_bring(Reads *r);
static void reads_begin(void) {
    if (!reads_told) reads_told = loop_timer(.4, reads_tell, NULL);
    work_post(reads_run, reads_done, reads.v[0]);
}
static void reads_done(void *user) {
    Reads *r = user;
    if (app.locked) { loop_timer(.5, reads_done, r); return; } // nothing changes, and nothing is said, behind the lock
    if (reads_told) loop_cancel(reads_told), reads_told = 0;
    if (app.ui) ui_toast_progress(app.ui, READS_KEY, NULL, 2);
    if (r->demo == app.demo && contacts_set_ask(r->paths, r->read, r->n, reads_done, r)) return;
    int kept = 0;
    for (int i = 0; i < r->n; i++) if (*r->paths[i]) r->paths[kept] = r->paths[i], r->read[kept++] = r->read[i]; else free(r->paths[i]); // left out
    r->n = kept;
    if (r->demo == app.demo && !(r->own && !account_first()) && reads_bring(r)) return;
    reads_end(r);
}
// Very many contacts are brought in a little at a time, before `then` asks for them. Stopped, those of all files go back, and `then` is not called
static void reads_brought(void *user, bool stopped) {
    Reads *r = user;
    if (stopped) {
        for (int i = 0; i < r->n; i++) if (r->read[i]) { if (is_dates(r->paths[i])) cal_at_hand(r->paths[i], r->read[i]); else if (is_msg(r->paths[i])) mail_import_at_hand(r->paths[i], r->read[i]); else contacts_read_drop(r->read[i]); }
        cal_at_hand(NULL, NULL), mail_import_at_hand(NULL, NULL);
        for (int i = 0; i < r->n; i++) free(r->paths[i]);
        r->n = 0;
        if (app.ui) ui_toast(app.ui, tr("Stopped. Nothing was changed."), NULL, NULL, NULL);
    }
    reads_end(r);
}
static bool reads_bring(Reads *r) {
    Vec(ContactFile *) all = {0};
    Vec(const char *) paths = {0};
    for (int i = 0; i < r->n; i++) if (r->read[i] && !is_dates(r->paths[i]) && !is_msg(r->paths[i])) vec_push(&all, contacts_read_in(r->read[i])), vec_push(&paths, r->paths[i]);
    contacts_import_into(r->people); // all of them go there, also those that come later
    const bool many = contacts_import_files(all.v, paths.v, all.n, reads_brought, r);
    contacts_import_into(0);
    vec_free(&all), vec_free(&paths);
    if (many) long_shown();
    return many;
}
static void reads_end(void *user) {
    Reads *r = user;
    if (app.locked && r->n) { loop_timer(.5, reads_end, r); return; }
    for (int i = 0; i < r->n; i++) if (r->read[i]) { if (is_dates(r->paths[i])) cal_at_hand(r->paths[i], r->read[i]); else if (is_msg(r->paths[i])) mail_import_at_hand(r->paths[i], r->read[i]); else contacts_bring_at_hand(r->paths[i], r->read[i]); }
    vec_del(&reads, 0);
    meant_for = r->calendar; // what is no longer there, or was not there yet, is not replaced by something else: it is said
    contacts_import_into(r->people);
    if (r->own && r->n && !account_first()) shell_error(tr("This account is no longer here."));
    else if (r->demo == app.demo && r->n) r->then(r->paths, r->n, r->user); // else it was meant for the demo, which is over
    meant_for = 0;
    contacts_import_into(0);
    cal_at_hand(NULL, NULL), contacts_bring_at_hand(NULL, NULL), mail_import_at_hand(NULL, NULL);
    for (int i = 0; i < r->n; i++) free(r->paths[i]);
    free(r->paths); free(r->read); free(r);
    if (reads.n) reads_begin();
    if (app.ui) ui_repaint(app.ui);
}
bool files_reading(void) { return reads.n > 0; }
void files_read(char **paths, int n, FilesFn then, void *user) { files_read_into(contacts_account(), paths, n, then, user); }
void files_read_into(int people, char **paths, int n, FilesFn then, void *user) {
    bool any = false;
    for (int i = 0; i < n; i++) any |= is_boxed(paths[i]);
    if (!any) { contacts_import_into(people), then(paths, n, user), contacts_import_into(0); return; } // nothing of it takes time
    Reads *r = xcalloc(1, sizeof *r);
    *r = (Reads){.paths = xcalloc((size_t)n, sizeof(char *)), .read = xcalloc((size_t)n, sizeof(void *)), .n = n, .then = then, .user = user, .demo = app.demo, .own = account_first(), .calendar = cal_default() ? cal_default() : -1, .people = people ? people : -1};
    for (int i = 0; i < n; i++) r->paths[i] = xstrdup(paths[i]);
    vec_push(&reads, r);
    if (reads.n == 1) reads_begin();
}
static void files_taken(char **paths, int count, void *user) { // one stays where one is, a word says where they are
    const int box = (int)(intptr_t)user;
    Buf bad = {0};
    int letters = 0, others = 0, fresh = 0, newer = 0, known = 0;
    bool people = false, mails = false;
    contacts_brought(NULL, 0);
    const char *before = act_last();
    act_group_begin();
    for (int i = 0; i < count; i++) {
        const char *p = paths[i];
        char err[256] = "";
        bool mail = is_letters(p);
        if (mail && !box_get(box)) file_not_in(&bad, count, p, box ? tr("The mailbox is no longer there.") : tr("Add an account first: the letters need a place on a server."));
        else if (mail && mail_import(p, box, err)) letters = letters < 0 || mail_imported() < 0 ? -1 : letters + mail_imported(), mails = letters; // 0: nothing new, see mail_imports_over
        else if (!mail && str_ends(p, ".ics") && cal_import(p, files_calendar(), err)) others++, cal_brought(&fresh, &newer, &known);
        else if (!mail && !str_ends(p, ".ics") && contacts_file(p) && contacts_bring(p, err)) others++, people = true;
        else file_not_in(&bad, count, p, err[0] ? err : tr("This file cannot be read here."));
    }
    char said[900] = ""; // how many there were, and what was left out
    if (people) contacts_brought(said, 400);
    if (fresh + newer + known) {
        size_t at = strlen(said);
        if (at) at += (size_t)snprintf(said + at, sizeof said - at, "%s", said[at - 1] == '.' ? " " : ". ");
        events_said(fresh, newer, known, said + at, (int)(sizeof said - at));
    }
    // Letters come first, and go up only now
    char now[1400], done[1400];
    snprintf(now, sizeof now, "%s%s%s", mails ? letters_said(letters, box, app.demo) : "", mails && *said ? ". " : "", said);
    snprintf(done, sizeof done, "%s%s%s", mails ? letters_said(letters, box, true) : "", mails && *said ? ". " : "", said);
    act_group_end(done);
    if (!app.ui) return;
    if (act_last() != before) toast_undo_as(now);
    else if (others) ui_toast(app.ui, *said ? said : tr("Imported"), NULL, NULL, NULL);
    if (bad.n) shell_error(bad.p);
    buf_free(&bad);
}
void files_dropped(const char *uris, size_t n, int box) {
    char **paths = NULL;
    const int count = uri_list_paths(uris, n, &paths);
    if (box <= 0) { // onto no mailbox in particular: the inbox, and which one that is stands now
        const Mailbox *inbox = account_first() ? box_role(account_first()->id, ROLE_INBOX) : NULL;
        box = inbox ? inbox->id : 0;
    }
    files_read(paths, count, files_taken, (void *)(intptr_t)box);
    for (int i = 0; i < count; i++) free(paths[i]);
    free(paths);
}

// ── Notifications ───────────────────────────────────────────────
static Vec(int) fresh;
static int note_timer;

static bool answers_sender(const Email *e);
static void note_open(const char *action, const char *token, const char *reply, void *user) { (void)action, (void)reply, (void)user; app_raise(token); }
// Written in the notification itself. Whatever happens to it, the words are sent or stand in an open letter. They are sent
// only when it is certain that nothing encrypted is answered: the letter is here whole, and so is what it brought along
static void note_write(int email, const char *words, const char *who, const char *subject, bool sealed, const char *token, bool ending) {
    Draft d = {0};
    bool there = email_get(email) != NULL;
    if (there) draft_reply_whole(email, &d);
    else { // deleted since, perhaps from another device
        d.account = account_first() ? account_first()->id : 0;
        if (*who) addrs_parse(who, &d.to);
        Buf s = {0};
        buf_fmt(&s, "%s%s", *subject && !str_istarts(subject, "re:") ? "Re: " : "", subject);
        d.subject = s.p;
    }
    Buf html = {0}, plain = {0}; // both forms carry the words: which one goes out depends on the letter answered
    buf_str(&html, "<p>");
    html_escape(&html, words, (int)strlen(words));
    buf_str(&html, "</p>");
    if (d.html) buf_str(&html, d.html);
    buf_str(&plain, words);
    if (d.text && *d.text) buf_str(&plain, "\n\n"), buf_str(&plain, d.text);
    free(d.html);
    free(d.text);
    d.html = html.p;
    d.text = plain.p;
    const Identity *me = there ? draft_sender(&d) : NULL;
    if (me && me->reply_to.n) addrs_copy(&d.reply_to, &me->reply_to); // as the composer does it
    d.encrypt = sealed || !there; // what answers an encrypted letter neither goes out nor lies among the drafts in the clear
    if (there && !sealed && about_secret(email_get(email)) == ABOUT_NOTHING && answers_sender(email_get(email)) && mail_send(&d, cfg.undo_send)) { draft_free(&d); return; }
    const Email *e = email_get(email);
    Composer *c;
    if (ending) c = compose_under(&d, e && e->thread ? e->thread : -1); // no window any more: it is kept, and is there at the next start
    else if (app.locked || compose_busy(NULL)) { // it comes some seconds after the press, and something else is being written by now; or it waits for the lock, and nothing of it shows before that
        if (!app.ui) app_raise(token);
        c = compose_aside(&d);
    } else app_raise(token), c = compose_open(&d);
    const bool aside = !ending && c->place == PLACE_TAB;
    if (!there) c->about = ABOUT_UNKNOWN, c->guess = GUESS_STAYS; // nobody can look any more, and it says so
    c->dirty = true, compose_touch(c), compose_save(c); // somebody wrote this
    if (aside) compose_unsent(c), c->told_locked = true; // that is said here
    if (ending || app.locked)
        notify(&(Note){.title = tr("Your answer was not sent yet"), .body = tr("Your words are kept in Fosta. Look at the letter there and send it."), .icon = brand_image(BRAND_APP, 128)}, note_open, NULL);
    if (!there) shell_error(tr("The letter you answered is gone. Your words are here."));
}
// The answer quotes the letter, and that is hardly ever here when a notification comes. The words wait with it, a few
// seconds at most. When it does not come, or the program ends before, nobody knows what they answer: then they are kept as a letter
typedef struct { int email; char *words, *who, *subject, *token; bool sealed; double until; } NoteAnswer; // until: so long it is looked at what it answers
static Vec(NoteAnswer *) note_answers;
static void note_answer_go(int i, bool ending) {
    NoteAnswer *a = note_answers.v[i];
    vec_del(&note_answers, i);
    note_write(a->email, a->words, a->who, a->subject, a->sealed || email_sealed(email_get(a->email)), a->token, ending); // what it is may have come with its words
    free(a->words), free(a->who), free(a->subject), free(a->token), free(a);
}
static void note_look(void *user) { // the letter is here, or will not come. What it brought along and what it answers itself may still have to be read
    for (int i = 0; i < note_answers.n; i++) if (note_answers.v[i] == user) {
        const NoteAnswer *a = user;
        const Email *e = email_get(a->email);
        const Account *in = e ? account_get(e->account) : NULL;
        if (e && !a->sealed && now_s() < a->until && about_secret(e) == ABOUT_MISSING && in && in->sync < 1) { loop_timer(.1, note_look, user); return; } // the earlier letter may be on its way
        if (e && e->body == BODY_READY && !a->sealed && now_s() < a->until && about_secret(e) == ABOUT_UNKNOWN) {
            about_learn(e);
            e = email_get(a->email);
            if (e && about_secret(e) == ABOUT_UNKNOWN && about_looking(e)) { loop_timer(.1, note_look, user); return; }
        }
        note_answer_go(i, false);
        return;
    }
}
static void note_here(int email, bool ok, void *user) { (void)email, (void)ok, note_look(user); }
void answers_flush(void) { while (note_answers.n) note_answer_go(0, true); }
static void note_answer(int email, const char *words, const char *who, const char *subject, bool sealed, const char *token) {
    NoteAnswer *a = xmalloc(sizeof *a);
    *a = (NoteAnswer){email, xstrdup(words), xstrdup(who), xstrdup(subject), token ? xstrdup(token) : NULL, sealed, now_s() + 8};
    vec_push(&note_answers, a);
    mail_when_here(email, note_here, a);
}
static void letter_show(const Email *e) { // where it lies, unless it is in the list already
    if (app.view != VIEW_MAIL || !row_of_thread(e->thread)) go_box(e->boxes.n ? e->boxes.v[0] : SMART_ALL_MAIL);
    app.cursor = app.query.threads ? e->thread : e->id;
    open_thread(e->thread);
}
// At night, as long as quiet hours were never chosen, a notification offers them: that is when they are missed
enum { NIGHT_FROM = 22, NIGHT_TO = 7 };
static struct tm local_now(void) {
    const time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    return tm;
}
static bool night_offered(void) {
    const int hour = local_now().tm_hour;
    return (cfg.quiet_from < 0 || cfg.quiet_to < 0) && (hour >= NIGHT_FROM || hour < NIGHT_TO);
}
static const char *full_hour(int hour) { // valid until the next call
    static char text[32];
    struct tm tm = local_now();
    tm.tm_hour = hour, tm.tm_min = tm.tm_sec = 0, tm.tm_isdst = -1;
    time_clock(text, sizeof text, (i64)mktime(&tm));
    return text;
}
static void night_back(void *user) { (void)user; cfg.quiet_from = cfg.quiet_to = -1; settings_changed(); }
static void night_changed(const char *action, const char *token, const char *reply, void *user) {
    (void)reply;
    if (str_eq(action, "undo")) { night_back(user); return; }
    app_raise(token);
    if (!app.locked) settings_open(PAGE_NOTIFY);
}
static void night_quiet(void) { // as the switch in Settings does it, and it is said where it was pressed
    cfg.quiet_from = NIGHT_FROM * 60, cfg.quiet_to = NIGHT_TO * 60;
    settings_changed();
    char from[32], to[32], text[400];
    snprintf(from, sizeof from, "%s", full_hour(NIGHT_FROM)), snprintf(to, sizeof to, "%s", full_hour(NIGHT_TO));
    if (app.ui && app_in_front()) {
        toasts_gone(night_back);
        snprintf(text, sizeof text, tr("Quiet from %s to %s. The hours are in Settings, Notifications."), from, to);
        ui_toast(app.ui, text, tr("Undo"), night_back, NULL);
        return;
    }
    const char *actions[] = {"default", tr("Change"), "undo", tr("Undo"), "change", tr("Change"), NULL};
    snprintf(text, sizeof text, tr("Quiet from %s to %s"), from, to);
    notify(&(Note){.title = text, .body = tr("Every night, until you change it."), .icon = brand_image(BRAND_APP, 128), .actions = actions}, night_changed, NULL);
}
static void several_clicked(const char *action, const char *token, const char *reply, void *user);
// Refused by the server after a press in a notification: where no window is in front it is said in one, too (444)
static struct { int account, looks; char *said; } pressed;
static void pressed_read(void *user) { // the desktop has it. Where there is none it stays, for the next window or the next start
    (void)user;
    Account *a = account_get(pressed.account);
    if (a) account_shown(a, pressed.said);
}
static void pressed_look(void *user) {
    Account *a = account_get(pressed.account);
    if (!a || app_in_front() || --pressed.looks < 0) { pressed.looks = 0; return; } // in the window the bar says it
    const Heard *is = account_next(a);
    if (!is) { loop_timer(1, pressed_look, user); return; }
    pressed.looks = 0;
    free(pressed.said);
    pressed.said = xstrdup(is->text);
    notify(&(Note){.title = pressed.said, .body = "", .icon = brand_image(BRAND_APP, 128), .taken = pressed_read}, several_clicked, NULL);
}
static void note_clicked(const char *action, const char *token, const char *reply, void *user) {
    int id = (int)(intptr_t)user;
    Email *e = email_get(id);
    char who[200] = "", subject[200] = "";
    bool sealed = email_sealed(e);
    for (int i = 0; i < COUNT(shown_notes); i++) if (shown_notes[i].email == id) {
        snprintf(who, sizeof who, "%s", shown_notes[i].who);
        snprintf(subject, sizeof subject, "%s", shown_notes[i].subject);
        sealed |= shown_notes[i].sealed;
    }
    note_gone(id);
    if (str_eq(action, "night")) { night_quiet(); return; }
    if (str_eq(action, "reply") && reply && *reply) { note_answer(id, reply, who, subject, sealed, token); return; }
    if (!e) return;
    if (str_eq(action, "archive") || str_eq(action, "read")) {
        act_left_alone();
        if (str_eq(action, "read")) act_flag(&id, 1, F_SEEN, true); else act_archive(&id, 1);
        const MayNot no = act_left_alone(); // the owner has changed his mind meanwhile
        if (no.n) notify(&(Note){.title = may_not_text(&no), .body = "", .icon = brand_image(BRAND_APP, 128)}, several_clicked, NULL);
        else {
            if (!pressed.looks) loop_timer(1, pressed_look, NULL);
            pressed.account = e->account, pressed.looks = 20;
        }
        return;
    }
    app_raise(token);
    letter_show(e);
    if (str_eq(action, "reply") || str_eq(action, "answer")) cmd_run(CMD_REPLY);
}
static void several_clicked(const char *action, const char *token, const char *reply, void *user) {
    (void)reply, (void)user;
    if (str_eq(action, "night")) { night_quiet(); return; }
    app_raise(token);
    cmd_run(CMD_GO_INBOX);
}
// An address that is too long keeps its end: that says who it is really from
static const char *note_name(const Email *e, char out[160]) {
    const char *name = sender_name(e);
    int n = (int)strlen(name), from = n - 38, to = 18;
    if (n <= 60 || !strchr(name, '@')) { snprintf(out, 160, "%s", name); return out; }
    while (to > 0 && ((u8)name[to] & 0xC0) == 0x80) to--;
    while (from < n && ((u8)name[from] & 0xC0) == 0x80) from++;
    snprintf(out, 160, "%.*s…%s", to, name, name + from);
    return out;
}
// The notification names who wrote, and shows nobody else. Words typed there go out only when he and he alone gets them: an answer to a
// mailing list may go to all of it (651). Else the button opens a letter, where one can see whom it goes to
static bool answers_sender(const Email *e) {
    Addrs to = {0}, cc = {0};
    if (e) draft_answers(e->id, false, &to, &cc);
    const bool one = to.n == 1 && !cc.n && e->from.n && str_ieq(to.v[0].email, e->from.v[0].email);
    addrs_free(&to), addrs_free(&cc);
    return one;
}
static int note_waits;
// Reply is offered when nothing speaks against it, and what files a letter has comes with its words: they are asked for, and waited for a little
static bool notes_wait(void) {
    enum { TIMES = 4 };
    bool wait = false;
    for (int i = 0; fresh.n <= 3 && note_waits < TIMES && mail_online() && i < fresh.n; i++) {
        const Email *e = email_get(fresh.v[i]);
        if (!e || email_sealed(e) || about_secret(e) != ABOUT_UNKNOWN || about_open_so_far(e) || about_sealed_file(e)) continue;
        about_learn(e);
        wait |= !about_open_so_far(email_get(fresh.v[i]));
    }
    note_waits = wait ? note_waits + 1 : 0;
    return wait;
}
static void notes_show(void *user) {
    (void)user;
    note_timer = 0;
    if (notes_wait()) { note_timer = loop_timer(.5, notes_show, NULL); return; }
    char body[768], title[320], name[160];
    bool shows = cfg.notify_shows > 0 && !app.locked;
    if (fresh.n > 3) {
        snprintf(title, sizeof title, tr("%d new letters"), fresh.n);
        Buf names = {0};
        for (int i = 0, shown = 0; i < fresh.n && shown < 3; i++) {
            Email *e = email_get(fresh.v[i]);
            if (!e || !e->from.n) continue;
            const char *who = note_name(e, name);
            if (names.p && strstr(names.p, who)) continue;
            if (names.n) buf_str(&names, ", ");
            buf_str(&names, who);
            shown++;
        }
        const bool night = night_offered();
        const char *actions[] = {"default", tr("Open"), night ? "night" : NULL, tr("Not at night"), NULL};
        const int note = notify(&(Note){.title = title, .body = shows && names.p ? names.p : "", .icon = brand_image(BRAND_APP, 128), .actions = actions,
                       .sound = cfg.notify_sound ? "message-new-email" : NULL}, several_clicked, NULL);
        note_shown(note, NULL);
        buf_free(&names);
    } else for (int i = 0; i < fresh.n; i++) {
        Email *e = email_get(fresh.v[i]);
        if (!e) continue;
        const Addr *from = e->from.n ? &e->from.v[0] : NULL;
        const char *actions[10] = {"default", tr("Open")};
        int k = 2, one = e->id; // only what can be done with it: somebody else's mailbox may allow less
        if (act_allowed(DEED_ARCHIVE, &one, 1, 0, 0, NULL)) actions[k++] = "archive", actions[k++] = tr("Archive|verb");
        if (night_offered()) actions[k++] = "night", actions[k++] = tr("Not at night"); // in the place of the next: more than these is too much
        else if (act_allowed(DEED_SEEN, &one, 1, 0, 0, NULL)) actions[k++] = "read", actions[k++] = tr("Mark as read");
        if (about_open_so_far(e)) actions[k++] = answers_sender(e) ? "reply" : "answer", actions[k++] = tr("Reply"); // else answered where it can be encrypted, after a click
        snprintf(title, sizeof title, "%.150s", shows && from ? note_name(e, name) : tr("New mail"));
        body[0] = 0;
        if (shows) {
            const char *words = cfg.notify_shows > 1 && e->preview && !email_sealed(e) ? e->preview : ""; // others may read along: never what came sealed
            snprintf(body, sizeof body, "%.160s%s%.200s", e->subject && *e->subject ? e->subject : tr("(no subject)"), *words ? "\n" : "", words);
        }
        int note = notify(&(Note){.title = title, .body = body, .icon = shows && from && !letter_forged(e) ? stamp_image(from, 64) : brand_image(BRAND_APP, 128), .actions = actions,
                       .sound = cfg.notify_sound && !i ? "message-new-email" : NULL}, note_clicked, (void *)(intptr_t)e->id);
        note_shown(note, e);
    }
    fresh.n = 0;
}
void app_notify(const Email *e) {
    if (!e || e->flags & (F_SEEN | F_JUNK | F_MUTED)) return;
    if (!notify_wanted(e->account, e->boxes.n ? e->boxes.v[0] : 0)) return;
    vec_push(&fresh, e->id);
    if (!note_timer) note_timer = loop_timer(.5, notes_show, NULL); // what arrives together is told together
}

// ── Letters of ours that have not gone ──────────────────────────
// "Sent to Beka" was said, and then the server refused it, or the connection broke. The person is told where he is: by the
// bar over the columns, by the desktop when the window is not in front; and the mark at Sent stays until it is dealt with
typedef struct { int id, note; bool seen; } Stuck; // seen: he has looked at it, or closed the bar
static Vec(Stuck) stuck;
static Stuck *stuck_find(int id) {
    for (int i = 0; i < stuck.n; i++) if (stuck.v[i].id == id) return &stuck.v[i];
    return NULL;
}
static void stuck_clicked(const char *action, const char *token, const char *reply, void *user) {
    (void)action, (void)reply;
    const Email *e = email_get((int)(intptr_t)user);
    app_raise(token);
    if (e) letter_show(e);
}
const char *letter_stuck(const OutItem *o) {
    const Email *e = email_get(o->email);
    return !o->doubt ? tr("Could not be sent") : !o->partly && e && e->send_at > time(NULL) ? tr("It may still be sent") // the server has it, for later, and does not let go of it
        : !o->partly ? tr("It may have arrived") // the connection broke in the middle: nobody can tell
        : o->again ? tr("A Bcc copy may not have arrived") : tr("It did not reach everybody");
}
static int stuck_tell(const OutItem *o) {
    const Email *e = email_get(o->email);
    if (!e || quiet_now()) return 0; // not notify_wanted: that is about new mail, and this one is his own (1042)
    char body[600] = "";
    if (cfg.notify_shows > 0 && !app.locked) snprintf(body, sizeof body, "%.160s\n%.300s", o->subject, o->error ? o->error : "");
    const char *actions[] = {"default", tr("Show"), NULL};
    return notify(&(Note){.title = cfg.notify_shows > 0 && !app.locked && o->partly ? letter_stuck(o) : o->doubt ? tr("A letter may not have arrived") : tr("A letter could not be sent"), .body = body, .icon = brand_image(BRAND_APP, 128),
                          .actions = actions, .urgent = true}, stuck_clicked, (void *)(intptr_t)e->id);
}
void stuck_check(void) { // the outbox has changed
    const bool begins = !app_run.hidden && now_s() - app_run.start < 10; // what lay here from an earlier run is said by the bar
    for (int i = stuck.n - 1; i >= 0; i--) { // gone, taken back, or tried again: then it is told anew
        bool still = false;
        for (int k = 0; k < outbox_count() && !still; k++) still = outbox_at(k).id == stuck.v[i].id && outbox_at(k).state == 2;
        if (still) continue;
        if (stuck.v[i].note) notify_close(stuck.v[i].note);
        vec_del(&stuck, i);
    }
    for (int k = 0; k < outbox_count(); k++) {
        OutItem o = outbox_at(k);
        if (o.state != 2 || stuck_find(o.id)) continue;
        vec_push(&stuck, ((Stuck){.id = o.id, .note = app_in_front() || begins ? 0 : stuck_tell(&o)}));
    }
}
void notes_away(void) {
    for (int i = 0; i < COUNT(shown_notes); i++) if (shown_notes[i].note) notify_close(shown_notes[i].note), shown_notes[i].note = 0; // whose it was stays: an answer may be on its way
    for (int i = 0; i < stuck.n; i++) { // that a letter has not gone is said once more, without a name
        if (!stuck.v[i].note || !notify_there(stuck.v[i].note)) continue;
        notify_close(stuck.v[i].note), stuck.v[i].note = 0;
        for (int k = 0; k < outbox_count(); k++) { const OutItem o = outbox_at(k); if (o.id == stuck.v[i].id) stuck.v[i].note = stuck_tell(&o); }
    }
}
bool stuck_letter(OutItem *newest, int *n) { // for the bar; n: how many there are that he has not seen
    *n = 0;
    for (int k = 0; k < outbox_count() && stuck.n; k++) {
        OutItem o = outbox_at(k);
        Stuck *s = o.state == 2 ? stuck_find(o.id) : NULL;
        const Email *e = s ? email_get(o.email) : NULL;
        if (e && app.view == VIEW_MAIL && app.thread == e->thread && !s->seen) { // it lies open, and says it itself
            s->seen = true;
            if (s->note) notify_close(s->note), s->note = 0;
        }
        if (s && !s->seen) *newest = o, ++*n;
    }
    return *n > 0;
}
void stuck_seen(void) { for (int i = 0; i < stuck.n; i++) stuck.v[i].seen = true; }
void stuck_show(void) {
    OutItem o;
    int n;
    const Email *e = stuck_letter(&o, &n) ? email_get(o.email) : NULL;
    if (e) letter_show(e);
}

// ── A conversation in a window of its own ───────────────────────
typedef struct { Window *win; UI *ui; int thread, letter; char title[256]; } LetterWin; // letter: the one it is about, 0: the conversation
static Vec(LetterWin *) letters;
static const UI *in_use; // the window that was typed or clicked in last

bool letter_window(int i, Window **w, UI **ui) { // for scripts
    if (i < 0 || i >= letters.n) return false;
    *w = letters.v[i]->win, *ui = letters.v[i]->ui;
    return true;
}
static void letter_close(LetterWin *l) {
    for (int i = 0; i < letters.n; i++) if (letters.v[i] == l) { vec_del(&letters, i); break; }
    if (in_use == l->ui) in_use = NULL;
    if (pick.ui == l->ui) pick.kind = PICK_NONE;
    if (ask.ui == l->ui) ask.open = false;
    reader_away(l->ui);
    ui_free(l->ui);
    win_close(l->win);
    free(l);
}
static bool letter_has_window(int email) {
    const Email *e = email_get(email);
    for (int i = 0; e && i < letters.n; i++) if (letters.v[i]->letter == email || (!letters.v[i]->letter && letters.v[i]->thread == e->thread)) return true;
    return false;
}
static void letter_closed_later(void *user) {
    for (int i = 0; i < letters.n; i++) {
        if (letters.v[i] != user) continue;
        if (ui_finish(letters.v[i]->ui, letter_closed_later, user)) letter_close(user); // what was typed before it comes first
        return;
    }
}
void windows_repaint(void) { for (int i = 0; i < letters.n; i++) ui_repaint(letters.v[i]->ui); }
void views_repaint(void) {
    if (main_ui()) ui_repaint(main_ui());
    windows_repaint();
}
void toasts_gone(void (*fn)(void *)) {
    ui_toast_drop(main_ui(), fn);
    for (int i = 0; i < letters.n; i++) ui_toast_drop(letters.v[i]->ui, fn);
}
void toasts_away(void) {
    ui_toasts_clear(main_ui());
    for (int i = 0; i < letters.n; i++) ui_toasts_clear(letters.v[i]->ui);
}
void toast_gone(void (*fn)(void *), const void *user) {
    ui_toast_drop_one(main_ui(), fn, user);
    for (int i = 0; i < letters.n; i++) ui_toast_drop_one(letters.v[i]->ui, fn, user);
}
bool window_in_use(const UI *ui) { return !letters.n || (in_use ? in_use == ui : !lent); }
double window_still(void) {
    if (!pressed_at) pressed_at = now_s(); // the program has just been started, as if by a key
    return now_s() - pressed_at;
}
void window_used(const UI *ui, const Event *e) {
    window_pressed(ui, e);
    if (e->type == EV_KEY || (e->type == EV_BUTTON && e->down) || (e->type == EV_FOCUS && e->focused)) in_use = ui;
}

static int left_next;
void letter_left(int next) { left_next = next; } // the letter of this window goes away; `next` comes after it in the list

// What the views changed in a letter's window that belongs to the main one: another mailbox, a search, the settings.
// It is taken over there, and the main window comes to the front
static bool wants_main(const App *was) {
    return meant_main || app.view != VIEW_MAIL || app.settings_open || app.palette_open || app.shortcuts_open || app.setup_open || app.searching ||
        app.sidebar_shown != was->sidebar_shown;
}
static void hand_over(void) {
    if (meant_main || app.view != VIEW_MAIL) home.view = app.view;
    if (meant_list) {
        if (!app.search[0]) home.thread = app.thread; // the one that was open there
        home.query = app.query, home.cursor = app.cursor, home.selected.n = 0;
        memcpy(home.search, app.search, sizeof home.search);
        home.query.search = home.search[0] ? app.search : NULL;
    }
    home.settings_open |= app.settings_open, home.palette_open |= app.palette_open, home.shortcuts_open |= app.shortcuts_open, home.setup_open |= app.setup_open;
    home.searching |= app.searching, home.sidebar_shown = app.sidebar_shown;
    if (app.settings_open) home.settings_page = app.settings_page;
}
static void raise_later(void *user) { (void)user; app_raise(NULL); if (app.ui) ui_repaint(app.ui); }
static void letter_wants_close(void *user) { loop_post(letter_closed_later, user); }
static void letter_event(Window *w, const Event *e, void *user) {
    LetterWin *l = user;
    if (e->type == EV_CLOSE) { loop_post(letter_closed_later, l); return; }
    if (e->type != EV_FRAME) { // while it is locked nothing but the title bar is there to be hit
        window_used(l->ui, e);
        if (!key_held(l->ui, e) && !ahead_takes(l->ui, e)) ui_event(l->ui, e);
        return;
    }
    // The views draw what `app` says: lend them ours for one frame
    home = app;
    lent = true, meant_main = main_up = meant_list = false;
    Email *about = l->letter ? email_get(l->letter) : NULL;
    if (l->letter) l->thread = about ? about->thread : 0; // gone meanwhile: so does the window
    const Thread *still = l->thread ? thread_get(l->thread) : NULL;
    if (!still || !still->emails.n) l->thread = 0;
    const int lent_as_letter = lent_letter = l->letter;
    app.win = w, app.ui = l->ui, app.thread = l->thread, app.view = VIEW_MAIL;
    app.selected = (typeof(app.selected)){0};
    app.palette_open = app.settings_open = app.shortcuts_open = app.setup_open = app.searching = false;
    App lent_as = app;
    l->ui->reduce_motion = cfg.reduce_motion;
    l->ui->text_scale = cfg.text_scale > 0 ? cfg.text_scale : 1;
    ui_begin(l->ui);
    Rect full = rect(0, 0, l->ui->w, l->ui->h), r = full;
    dl_rect(l->ui->d, full, l->ui->t->ink, 0);
    undo_check();
    Thread *t = app.thread ? thread_get(app.thread) : NULL;
    Email *first = about ? about : t && t->emails.n ? email_get(t->emails.v[0]) : NULL;
    const char *title = app.locked || !first ? APP_NAME : first->subject && *first->subject ? first->subject : tr("(no subject)");
    if (strcmp(title, l->title)) snprintf(l->title, sizeof l->title, "%s", title), win_set_title(w, l->title);
    bool own = shell_title(&r, l->title, letter_wants_close, l);
    if (app.locked) ui_empty(l->ui, r, IC_LOCK, tr("Fosta is locked"), tr("Unlock it in the main window."));
    else {
        if (app.thread) view_reader(r);
        reader_keys();
        commands_keys();
        if (window_in_use(l->ui)) view_event_editor(), view_contact_editor();
        if (window_in_use(l->ui)) view_contact_card(), view_preview();
        view_pickers();
    }
    if (own && !win_maximized(w)) shell_edges(full);
    ui_end(l->ui);
    win_present(w, l->ui->d);
    text_gc();
    int stood = lent_as.thread;
    bool over = wants_main(&lent_as);
    if (!over) l->thread = app.thread, l->letter = lent_letter;
    home.composers = app.composers;
    vec_free(&app.selected);
    if (over) hand_over();
    app = home;
    lent = false;
    // What is written here has a window of its own, or else its place in the main one
    bool writes = main_up;
    for (int i = 0; i < app.composers.n; i++) {
        Composer *c = app.composers.v[i];
        if (!c->win && c->ui == l->ui) c->ui = app.ui, writes = true;
    }
    int was = lent_as_letter; // archived or deleted from here: the main window must not stand on it
    if (!l->thread && !over && (was && !app.query.threads ? !list_has(was) : !row_of_thread(stood))) {
        if (app.thread == stood && (!was || app.query.threads || app.cursor == was)) app.thread = 0;
        if (app.cursor && !list_has(app.cursor)) app.cursor = left_next && list_has(left_next) ? left_next : 0;
    }
    if (over || writes) loop_post(raise_later, NULL);
    if (!l->thread) loop_post(letter_closed_later, l); // archived, deleted, or Esc
}
void open_message_window(int thread, int letter) {
    Thread *t = thread_get(thread);
    Email *e = letter ? email_get(letter) : t && t->emails.n ? email_get(t->emails.v[0]) : NULL;
    if (!e) return;
    LetterWin *l = xcalloc(1, sizeof *l);
    l->thread = thread, l->letter = letter;
    l->win = win_open(e->subject && *e->subject ? e->subject : tr("(no subject)"), 820, 900, 380, 400, letter_event, l);
    l->ui = ui_new(l->win);
    vec_push(&letters, l);
    win_redraw(l->win);
}
bool windows_open(void) { return letters.n > 0; }
void windows_close(void) { while (letters.n) letter_close(letters.v[0]); }
