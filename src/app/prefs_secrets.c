// Where passwords are kept, said as it is. Everything here may take a while
// (a slow chip, a keyring that asks for its password), so a thread does it.
#include "app/prefs.h"
#include "base/loop.h"
#include <pthread.h>

static Keeping kp;
typedef struct { Keeping k; const void *dirs; bool move, ok; char why[768]; } Task;

static void task_done(void *user) {
    Task *t = user;
    kp = t->k;
    kp.known = true;
    if (t->move && app.ui) {
        if (t->ok) ui_toast(app.ui, tr("Moved the passwords to the keyring"), NULL, NULL, NULL);
        snprintf(kp.why, sizeof kp.why, "%s", t->ok ? "" : *t->why ? t->why : tr("The keyring did not take the passwords. They are still in the file."));
    }
    free(t);
    if (app.ui) ui_repaint(app.ui);
}
static void *task_run(void *user) {
    Task *t = user;
    dirs_stay(t->dirs);
    if (t->move) {
        t->ok = secret_migrate();
        if (!t->ok) snprintf(t->why, sizeof t->why, "%s", secret_why()); // belongs to this thread
    }
    t->k.store = secret_store();
    t->k.guard = secret_guard();
    t->k.movable = secret_can_migrate();
    loop_post(task_done, t);
    return NULL;
}
static void task_start(bool move) {
    if (kp.busy) return;
    kp.busy = true;
    Task *t = xcalloc(1, sizeof *t);
    t->move = move;
    t->dirs = dirs_here();
    pthread_t th;
    if (pthread_create(&th, NULL, task_run, t)) { free(t); kp.busy = false; }
    else pthread_detach(th);
}
const Keeping *keeping(void) {
    if (!kp.known) task_start(false);
    return &kp;
}
void keeping_move(void) { task_start(true); }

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
    if (*k->why) { pref_para(pf.x, pf.w, T_SMALL, ui->t->danger, k->why); pf.y += 8; }
}
