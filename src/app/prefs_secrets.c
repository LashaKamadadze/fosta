// Where passwords are kept, said as it is. Everything here may take a while
// (a slow chip, a keyring that asks for its password), so a thread does it.
#include "app/prefs.h"
#include "base/loop.h"
#include <pthread.h>

static Keeping kp;
typedef enum { LOOK, MOVE, ANEW, WITHOUT } Todo;
typedef struct { Keeping k; const void *dirs; Todo what; bool ok; Anew anew; char why[768]; } Task;
static bool ask_anew, ask_without;

static const char *done_text(const Task *t) {
    switch (t->what) {
    case LOOK: break;
    case MOVE: return tr("Moved the passwords to the keyring");
    case ANEW: return t->anew == ANEW_DONE ? tr("There is a new file for the passwords now") : tr("The file with the passwords opens again. Nothing was changed.");
    case WITHOUT: return t->anew == ANEW_DONE ? tr("Passwords are kept in a file from now on") : tr("Your keyring is running again. Nothing was changed.");
    }
    return "";
}
static void task_done(void *user) {
    Task *t = user;
    kp = t->k;
    kp.known = true;
    if (t->what && app.ui) {
        if (t->ok) ui_toast(app.ui, done_text(t), NULL, NULL, NULL);
        if (t->ok && t->what != MOVE) mail_sync_now(); // what waited for the old one is asked for again, and what the banner says with it
        snprintf(kp.why, sizeof kp.why, "%s", t->ok ? "" : *t->why ? t->why : tr("The keyring did not take the passwords. They are still in the file."));
    }
    free(t);
    if (app.ui) ui_repaint(app.ui);
}
static void *task_run(void *user) {
    Task *t = user;
    dirs_stay(t->dirs);
    if (t->what) {
        if (t->what == MOVE) t->ok = secret_migrate();
        else t->ok = (t->anew = t->what == ANEW ? secret_begin_anew() : secret_without_keyring()) != ANEW_FAILED;
        if (!t->ok) snprintf(t->why, sizeof t->why, "%s", secret_why()); // belongs to this thread
    }
    t->k.store = secret_store();
    t->k.guard = secret_guard();
    t->k.movable = secret_can_migrate();
    t->k.stuck = secret_file_stuck();
    t->k.gone = secret_keyring_gone();
    loop_post(task_done, t);
    return NULL;
}
static void task_start(Todo what) {
    if (kp.busy) return;
    kp.busy = true;
    Task *t = xcalloc(1, sizeof *t);
    t->what = what;
    t->dirs = dirs_here();
    pthread_t th;
    if (pthread_create(&th, NULL, task_run, t)) { free(t); kp.busy = false; }
    else pthread_detach(th);
}
const Keeping *keeping(void) {
    if (!kp.known) task_start(LOOK);
    return &kp;
}
void keeping_move(void) { task_start(MOVE); }

const char *keeping_text(void) {
    if (!kp.known) return "";
    if (kp.store == SECRET_SERVICE) return tr("It is kept in the keyring of your desktop, which protects it with a password of its own.");
    if (kp.store != SECRET_FILE) return tr("Your keyring does not answer just now. Until it does the password cannot be saved, and Fosta asks for it again at the next start.");
    return kp.guard == GUARD_CHIP
        ? tr("No keyring is running, so it is kept in a file that is sealed by this computer’s security chip. A copy of the file, or of the whole disk, is of no use on another computer.")
        : tr("No keyring is running, so it is kept in a file on this computer. Whoever gets hold of the disk can read it, unless the whole disk is encrypted.");
}
void keeping_section(void) { // on the accounts page
    const Keeping *k = keeping();
    UI *ui = app.ui;
    if (!k->known) return;
    pref_section("Where passwords are kept", NULL);
    bool chip = k->guard == GUARD_CHIP, ring = k->store == SECRET_SERVICE;
    const char *label = ring ? "In the keyring of your desktop" : k->store != SECRET_FILE ? "The keyring does not answer" : chip ? "In a file, sealed by the security chip" : "In a file that is only as safe as the disk";
    const char *hint = ring ? "The keyring protects them with a password of its own."
                     : k->store != SECRET_FILE ? "New passwords cannot be saved until it does. Unlock the keyring, or start it."
                     : chip ? "A copy of the file, or of the whole disk, is of no use on another computer. Programs that you start can read it."
                     : "Whoever gets hold of the disk can read them, unless the whole disk is encrypted. A keyring, like GNOME Keyring or KWallet, would protect them better.";
    pref_row_as(OURS, label, hint, "password secret keyring storage encryption tpm chip", 0, NULL);
    if (k->movable && pref_button("Some passwords are still in a file", "They are from before the keyring was there.", "password keyring migrate move", IC_KEY, k->busy ? "Moving" : "Move them to the keyring", k->busy ? BTN_DISABLED : 0)) keeping_move();
    if (k->stuck && pref_button("The file with the passwords does not open", "It is damaged or from another computer, or the security chip cannot be used now. Nothing new is saved there until it opens.", "password security chip tpm new file damaged", IC_KEY, "Start a new file", k->busy ? BTN_DISABLED : BTN_DANGER)) ask_anew = true;
    if (ui_confirm(ui, ID("keeping-anew"), &ask_anew, tr("Start a new file for the passwords?"),
                   tr("The old file is kept, but Fosta no longer reads it. You will have to type your passwords again. What was locked with the old file can no longer be opened: unfinished letters, letters that wait to be sent, and the private keys of certificates."), tr("Start a new file"), true) == 1) task_start(ANEW);
    if (k->gone && pref_button("The keyring with your passwords is not running", "Start it, and everything is as it was. Only if you have removed it for good, go on without it.", "password keyring gone removed file", IC_KEY, "Go on without it", k->busy ? BTN_DISABLED : BTN_DANGER)) ask_without = true;
    if (ui_confirm(ui, ID("keeping-without"), &ask_without, tr("Go on without the keyring?"),
                   tr("Passwords are kept in a file from now on. Those that are in the keyring you will have to type again. What was locked with a key from there can no longer be opened: unfinished letters, letters that wait to be sent, and the private keys of certificates."), tr("Go on without it"), true) == 1) task_start(WITHOUT);
    if (*k->why) { pref_para(pf.x, pf.w, T_SMALL, ui->t->danger, k->why); pf.y += 8; }
}
