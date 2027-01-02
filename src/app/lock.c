// The app lock: a passphrase in front of the window. It keeps out whoever sits
// down at this computer; it is not what encrypts the mail.
#include "app/prefs.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <unistd.h>

int lock_rounds = 600000; // about a third of a second; tests take fewer

static const char *lock_path(void) {
    static _Thread_local char p[1100];
    snprintf(p, sizeof p, "%s/lock", dir_data());
    return p;
}
typedef struct { int rounds; u8 salt[16], hash[32]; } Lock;
typedef struct { FileDone done; void *user; } LockSet;
static bool hex(const char *s, u8 *out, int n) {
    for (int i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + i * 2, "%2x", &v) != 1) return false;
        out[i] = (u8)v;
    }
    return true;
}
static bool lock_read(Lock *l) {
    Buf b = {0};
    char salt[33] = "", hash[65] = "";
    bool ok = late_read(lock_path(), &b) && b.p && sscanf(b.p, "pbkdf2-sha256 %d %32[0-9a-f] %64[0-9a-f]", &l->rounds, salt, hash) == 3 &&
              l->rounds > 0 && l->rounds <= 10000000 && strlen(salt) == 32 && strlen(hash) == 64 && hex(salt, l->salt, 16) && hex(hash, l->hash, 32);
    buf_free(&b);
    return ok;
}
static int enabled = -1;
static const void *enabled_in; // the demo has a lock of its own
bool lock_enabled(void) {
    if (enabled_in != dirs_here()) enabled = -1, enabled_in = dirs_here();
    if (enabled < 0) {
        Buf b = {0};
        enabled = late_read(lock_path(), &b) || (errno != ENOENT && !access(lock_path(), F_OK)); // a damaged one still locks
        buf_free(&b);
    }
    return enabled;
}
bool lock_check(const char *pass) {
    Lock l;
    if (!lock_enabled()) return true;
    if (!lock_read(&l)) return false;
    u8 got[32];
    pbkdf2_sha256(pass, l.salt, sizeof l.salt, l.rounds, got, sizeof got);
    bool ok = ct_equal(got, l.hash, 32);
    wipe(got, sizeof got);
    return ok;
}
static void lock_known(void *user, int why) { // it may not have got there: then the one before holds
    LockSet *s = user;
    enabled = -1;
    if (s->done) s->done(s->user, why);
    free(s);
}
void lock_set(const char *pass, FileDone done, void *user) {
    LockSet *s = xcalloc(1, sizeof *s);
    *s = (LockSet){done, user};
    enabled = -1;
    if (!pass || !*pass) { file_later(lock_path(), NULL, 0, 0, lock_known, s); return; }
    Lock l = {.rounds = lock_rounds};
    random_bytes(l.salt, sizeof l.salt);
    pbkdf2_sha256(pass, l.salt, sizeof l.salt, l.rounds, l.hash, sizeof l.hash);
    Buf b = {0};
    buf_fmt(&b, "pbkdf2-sha256 %d ", l.rounds);
    for (int i = 0; i < 16; i++) buf_fmt(&b, "%02x", l.salt[i]);
    buf_ch(&b, ' ');
    for (int i = 0; i < 32; i++) buf_fmt(&b, "%02x", l.hash[i]);
    buf_ch(&b, '\n');
    file_later(lock_path(), b.p, b.n, 0600, lock_known, s);
    buf_free(&b);
}

// ── The locked window ───────────────────────────────────────────
static struct {
    Buf pass;
    bool busy, wrong, focused;
    char *next;           // entered while the one before was still being checked: its turn comes after that
    int tries;
    double tail;          // it opened in the middle of a word: the passphrase was being typed once more
    double wait_until, shook;
} lk = {.pass.secret = true};
typedef struct { char *pass; bool ok; } Try;
static void try_start(char *pass);
static void forget(char *pass) { if (pass) wipe(pass, strlen(pass)), free(pass); }
static void try_done(void *user) {
    Try *t = user;
    char *next = lk.next;
    lk.next = NULL;
    lk.busy = false;
    if (t->ok) {
        app.locked = false;
        lk.tries = 0;
        lk.wrong = lk.focused = false;
        lk.tail = lk.pass.n || next ? now_s() : 0;
        pref_wipe(&lk.pass);
    } else {
        lk.wrong = true;
        lk.shook = now_s();
        // Slower and slower, so that guessing by hand leads nowhere
        if (++lk.tries >= 5) lk.wait_until = now_s() + MIN(300, 5 << MIN(lk.tries - 5, 6));
    }
    if (next && !t->ok && now_s() >= lk.wait_until) try_start(next);
    else forget(next);
    free(t);
    if (app.ui) ui_repaint(app.ui);
}
// The rest of a passphrase that is typed once more while the first one opens must not land in a letter, nor be taken for shortcuts
bool lock_tail(const Event *e) {
    if (!lk.tail) return false;
    if (now_s() - lk.tail > 1 || (e->type == EV_BUTTON && e->down) || app.locked) { lk.tail = 0; return false; }
    if (e->type != EV_KEY && e->type != EV_TEXT && e->type != EV_PREEDIT) return false;
    lk.tail = e->type == EV_KEY && e->down && e->key == KEY_ENTER ? 0 : now_s();
    return true;
}
static void *try_run(void *user) { // the hash is slow on purpose: not on the interface thread
    Try *t = user;
    t->ok = lock_check(t->pass);
    wipe(t->pass, strlen(t->pass));
    free(t->pass);
    loop_post(try_done, t);
    return NULL;
}
static void try_start(char *pass) { // takes it over
    Try *t = xcalloc(1, sizeof *t);
    t->pass = pass;
    lk.busy = true;
    lk.wrong = false;
    pthread_t th;
    if (pthread_create(&th, NULL, try_run, t)) try_run(t);
    else pthread_detach(th);
}
static void lock_try(void) {
    if (!lk.pass.n || now_s() < lk.wait_until) return;
    char *pass = xstrdup(lk.pass.p);
    pref_wipe(&lk.pass);
    if (!lk.busy) { try_start(pass); return; }
    forget(lk.next);
    lk.next = pass;
}
void view_lock(void) {
    UI *ui = app.ui;
    if (!app.locked) return;
    if (!lock_enabled()) { app.locked = false; ui_repaint(ui); return; }
    app.palette_open = app.shortcuts_open = false;
    if (!prefs_unfinished()) app.settings_open = false; // else what is not complete would be gone after it is unlocked
    dl_rect(ui->d, rect(0, 0, ui->w, ui->h), ui->t->ink, 0);
    // A closed envelope: the flap is down and the stamp is on it
    float w = MIN(440, ui->w - 40), h = roundf(w * .62f);
    // Large text in a narrow window: what is said below may take more lines, and the button goes under the field
    const char *open = tr("Unlock"), *hint = tr("Passphrase"), *again = arena_printf(&ui->frame, tr("Not the right passphrase. Try again in %d seconds."), 300);
    float bw = ui_button_width(ui, IC_NONE, open, BTN_PRIMARY), sl = pref_line(T_SMALL), note_h = MAX(20, dl_paragraph(NULL, ui_type(ui, T_SMALL), rect(0, 0, w - 56, 0), sl, 0, 0, again, -1));
    bool below = w - 56 - bw - 8 < text_width_l(ui->d, ui_type(ui, T_BODY), hint, -1) + 80; // the lock and the eye
    h += note_h - 20 + (below ? 44 : 0);
    float x = roundf((ui->w - w) / 2), y = roundf((ui->h - h) / 2);
    Rect env = {x, y, w, h};
    dl_shadow(ui->d, env, 10, 32, 8, ui->t->shadow);
    dl_rect(ui->d, env, ui->t->sheet, 10);
    Account *a = pref_own_at(0);
    Addr me = {a ? a->identities.n ? a->identities.v[0].name : a->name : NULL, a ? a->email : (char *)APP_ID};
    stamp_view(rect(x + w - 24 - 56, y + 24, 56, 67), &me, 1, 0);
    const char *title = tr("Fosta is locked");
    ui_text(ui, rect(x + 28, y + 28, w - 130, pref_line(T_TITLE)), pref_fit(title, w - 130, T_TITLE, true), ui->t->text, -1, title);
    ui_text(ui, rect(x + 28, y + 32 + pref_line(T_TITLE), w - 130, pref_line(T_BODY)), T_BODY, ui->t->text2, -1, a ? a->email : "");
    double left = lk.wait_until - now_s();
    Rect row = rect(x + 28, y + h - 28 - 2 - note_h - 36 - (below ? 44 : 0), w - 56, 36), go = below ? rect(row.x, row.y + 44, bw, 36) : cut_right(&row, bw);
    if (!below) row.w -= 8;
    Id id = ID("lock-pass");
    if (!lk.focused && !quit_asked()) { ui_focus(ui, id); lk.focused = true; }
    int f = ui_field(ui, id, row, &lk.pass, (FieldOpt){.placeholder = hint, .icon = IC_LOCK, .password = true, .type = T_BODY});
    bool can = !lk.busy && left <= 0;
    if (ui_button(ui, ID("lock-open"), go, IC_NONE, open, BTN_PRIMARY | (can ? 0 : BTN_DISABLED)) || f & FIELD_ENTER) lock_try();
    Rect note = rect(row.x, go.y + go.h + 8, w - 56, note_h);
    if (lk.busy) { ui_text(ui, note, T_SMALL, ui->t->text2, -1, tr("Checking")); }
    else if (left > 0) {
        if (left <= 1) dl_paragraph(ui->d, ui_type(ui, T_SMALL), note, sl, 0, ui->t->danger, tr("Not the right passphrase. Try again in 1 second."), -1);
        else dl_paragraph(ui->d, ui_type(ui, T_SMALL), note, sl, 0, ui->t->danger, arena_printf(&ui->frame, tr("Not the right passphrase. Try again in %d seconds."), (int)ceil(left)), -1);
        ui_repaint_in(ui, .25);
    } else if (lk.wrong) dl_paragraph(ui->d, ui_type(ui, T_SMALL), note, sl, 0, ui->t->danger, tr("Not the right passphrase. Try again."), -1);
}
