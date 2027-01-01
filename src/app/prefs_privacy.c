// Privacy: pictures, receipts, links, people, the lock, and encryption keys.
#include "app/prefs.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include "sys/box.h"

static struct {
    // The lock
    bool lock_form, lock_change;
    Buf old, pass, again;
    const char *lock_error;
    double lock_waits; // since when the disk is waited for; 0: not
    // Lists
    Buf allow;
    const char *allow_error;
    bool more, no_box; // about the box: the details are open; none could be asked
} pr = {.old.secret = true, .pass.secret = true, .again.secret = true};

void pref_wipe(Buf *b) { if (b->p) wipe(b->p, b->cap); b->n = 0; } // all of the room: it may have been longer a moment ago
static void box_asked(void);
void privacy_leave(void) {
    pr.more = pr.no_box = false;
    box_asked();
    pref_wipe(&pr.old); pref_wipe(&pr.pass); pref_wipe(&pr.again);
    pr.lock_form = false, pr.lock_waits = 0;
    pr.lock_error = pr.allow_error = NULL;
    pgp_leave();
}
void pref_error(const char *s) {
    if (!s) return;
    pref_para(pf.x, pf.w, T_SMALL, app.ui->t->danger, tr(s));
    pf.y += 8;
}
static void note_shows(void *user) { (void)user; if (pr.lock_waits && app.ui) ui_repaint(app.ui); }
static void lock_saved(void *set, int why) { // only now it is said: a power cut would have the one before again
    const bool here = pr.lock_waits;
    pr.lock_waits = 0;
    if (why && here) pr.lock_error = "The passphrase could not be saved. Check that there is room on the disk.";
    else if (why) shell_error(tr("The passphrase could not be saved. Check that there is room on the disk."));
    else {
        if (!set && cfg.lock_on_idle) { cfg.lock_on_idle = false; settings_changed(); }
        if (app.ui) ui_toast(app.ui, set ? tr("The passphrase is set") : tr("The lock is off"), NULL, NULL, NULL);
        if (here) privacy_leave();
    }
    if (app.ui) ui_repaint(app.ui);
}
// Two fields and what they do, right under each other
void pref_password(const char *label, const char *hint, Id id, Buf *b, int *f) {
    Rect c;
    if (!pref_row_as(OURS, label, hint, NULL, MIN(280, pf.w), &c)) return;
    *f |= pref_field(id, c, b, (FieldOpt){.password = true, .type = T_BODY});
    pref_name(id, c, tr(label), hint ? tr(hint) : NULL);
}
bool pref_form(const char *go, bool can, bool *cancelled) {
    UI *ui = app.ui;
    const char *g = tr(go), *c = tr("Cancel");
    float gw = ui_button_width(ui, IC_NONE, g, BTN_PRIMARY), cw = ui_button_width(ui, IC_NONE, c, 0);
    Rect r = pref_block(48);
    *cancelled = ui_button(ui, ID("form-cancel"), rect(r.x + r.w - gw - 8 - cw, r.y + 8, cw, 32), IC_NONE, c, 0);
    return ui_button(ui, ID("form-go"), rect(r.x + r.w - gw, r.y + 8, gw, 32), IC_NONE, g, BTN_PRIMARY | (can ? 0 : BTN_DISABLED));
}

// ── The lock ────────────────────────────────────────────────────
static void lock_section(void) {
    UI *ui = app.ui;
    pref_section("Lock", "Asks for a passphrase before it shows anything. For a computer that others use too.");
    bool on = lock_enabled();
    if (!pr.lock_form) {
        if (!on) {
            if (pref_button("Lock with a passphrase", NULL, "password pin security", IC_LOCK, "Set a passphrase", 0)) {
                if (pf.needle) settings_open(PAGE_PRIVACY);
                pr.lock_form = true; pr.lock_change = false;
                ui_focus(ui, ID("lock-new"));
            }
            return;
        }
        if (pref_button("The lock is on", "Fosta asks for the passphrase when it starts.", "password pin security passphrase", IC_LOCK, "Lock now", 0)) { app.settings_open = false; app_lock(); }
        pref_toggle("Lock when I am away", "After a while without a key or a click.", "idle timeout", &cfg.lock_on_idle);
        if (cfg.lock_on_idle) {
            static const int mins[] = {1, 5, 10, 30, 60};
            const char *names[COUNT(mins)];
            int at = 0;
            for (int i = 0; i < COUNT(mins); i++) { names[i] = mins[i] == 1 ? tr("1 minute") : arena_printf(&ui->frame, tr("%d minutes"), mins[i]); if (cfg.lock_minutes >= mins[i]) at = i; }
            if (pref_select("After", NULL, "idle lock minutes", names, COUNT(mins), &at)) { cfg.lock_minutes = mins[at]; settings_changed(); }
        }
        if (pref_button("Passphrase", "Leave the new one empty to remove the lock.", "change remove lock", IC_KEY, "Change", 0)) { pr.lock_form = pr.lock_change = true; ui_focus(ui, ID("lock-old")); }
        return;
    }
    if (pf.needle) return;
    int f = 0;
    if (pr.lock_change) pref_password("Current passphrase", NULL, ID("lock-old"), &pr.old, &f);
    pref_password("New passphrase", "If you forget it, the way back in is to delete the file “lock” in the data folder.", ID("lock-new"), &pr.pass, &f);
    pref_password("The same again", NULL, ID("lock-again"), &pr.again, &f);
    if (f & FIELD_CHANGED) pr.lock_error = NULL;
    if (pr.lock_waits && now_s() - pr.lock_waits > .3) pref_note("The disk is slow. This is not saved yet.");
    pref_error(pr.lock_error);
    bool cancel, go = pref_form(pr.lock_change && !pr.pass.n ? "Remove the lock" : "Set the passphrase", !pr.lock_waits && (pr.lock_change || pr.pass.n), &cancel) || f & FIELD_ENTER;
    if (cancel) { privacy_leave(); return; }
    if (!go || pr.lock_waits) return;
    const char *pass = pr.pass.p ? pr.pass.p : "", *again = pr.again.p ? pr.again.p : "";
    if (strcmp(pass, again)) pr.lock_error = "The two passphrases differ.";
    else if (!pr.lock_change && !*pass) pr.lock_error = "Enter a passphrase first.";
    else if (*pass && strlen(pass) < 6) pr.lock_error = "Use at least six characters.";
    else if (pr.lock_change && !lock_check(pr.old.p ? pr.old.p : "")) pr.lock_error = "The current passphrase is not right.";
    else pr.lock_waits = now_s(), loop_timer(.35, note_shows, NULL), lock_set(pass, lock_saved, (void *)(intptr_t)!!*pass);
}

// ── What holds where foreign bytes are read ─────────────────────
// docs/sandbox.md, rule 6: only what this version and this system really do, and what the system cannot do as plainly.
// First what somebody wants to know: am I protected, from what, and from what not
static const char *box_words(Arena *a, const BoxHolds *h) {
    if (box_none()) return tr("No letter can be shown just now. Fosta opens them only in a separate room, away from your keys and passwords, and this computer cannot start one. Close something and try again.");
    // Never "letters": the envelopes of encrypted ones are read beside the keys, box_more says so
    const char *where = tr("Fosta opens the contents of letters, pictures and PDF files in a separate room, away from your keys and passwords.");
    if (!h->letters || !h->pictures || !h->pdf) {
        const char *parts[] = {h->letters ? tr("the contents of letters") : NULL, h->pictures ? tr("pictures") : NULL, h->pdf ? tr("PDF files") : NULL};
        const char *list = "";
        for (int i = 0; i < COUNT(parts); i++) if (parts[i]) list = arena_printf(a, "%s%s%s", list, *list ? ", " : "", parts[i]);
        where = *list ? arena_printf(a, tr("Opened in a separate room, away from your keys and passwords: %s."), list) : NULL;
    }
    const char *shut = !h->known || !where ? NULL // no room has been opened yet, so nobody knows how well this system shuts it
                     : h->files && h->network ? tr("A harmful one stays locked in there: it can reach neither your files nor the internet.")
                     : h->files ? tr("A harmful one cannot reach your files from there. But this system cannot keep it from the internet.")
                     : h->network ? tr("A harmful one cannot reach the internet from there. But this system cannot keep it from your files.")
                     : tr("But this system cannot lock that room: a harmful one could still reach your files and the internet.");
    const char *not = tr("Nothing here protects you from a letter that lies to you, or from links and files that you open in other programs.");
    return arena_printf(a, "%s%s%s%s%s", where ? where : "", where ? " " : "", shut ? shut : "", shut ? " " : "", not);
}
// The rest, for who asks: a line each
static const char *box_more(Arena *a, const BoxHolds *h) {
    const char *parts[] = {h->calendars ? tr("calendar files") : NULL, h->contacts ? tr("contact files") : NULL, h->pasted ? tr("what you paste") : NULL};
    const char *list = "", *all = "";
    for (int i = 0; i < COUNT(parts); i++) if (parts[i]) list = arena_printf(a, "%s%s%s", list, *list ? ", " : "", parts[i]);
    const char *lines[] = {
        *list ? arena_printf(a, tr("Opened in such a room as well: %s."), list) : NULL,
        h->known && h->calls && (h->files || h->network) ? tr("The room is a process of its own. The system ends it as soon as it tries something that it is not allowed to do.") : tr("The room is a process of its own."),
        tr("The envelope of an encrypted or signed letter is opened outside of it, beside your keys, because they are needed for that."),
        h->self ? tr("Fosta itself gives up rights that it never needs.") : NULL,
        h->fenced ? tr("Fosta saves only in its own folders, and where you tell it to.") : NULL,
        h->self || h->fenced ? tr("That makes an attack harder, but it is a fence and not a wall.") : NULL};
    for (int i = 0; i < COUNT(lines); i++) if (lines[i]) all = arena_printf(a, "%s%s%s", all, *all ? "\n" : "", lines[i]);
    return all;
}
static Box *asked; // before the first letter nobody has heard from a box what this system can do: one is started and asked
static void box_asked(void) { box_free(asked); asked = NULL; }
static void box_row(void) { // the last one: it may say more in a moment, and then nothing moves
    UI *ui = app.ui;
    BoxHolds h = box_holds();
    if (!h.known && !pr.no_box) {
        Buf none = {0};
        if (!asked) asked = box_take(BOX_JOB);
        if (!asked || box_receive(asked, &none, 0) < 0) pr.no_box = true, box_asked();
        buf_free(&none);
        h = box_holds();
        if (!h.known) ui_repaint_in(ui, .1);
    }
    if (h.known && asked) box_asked();
    pref_section("Harmful letters", NULL);
    if (!pref_row("How Fosta protects you", box_words(&ui->frame, &h), "protection attack hacker safe sandbox security virus malware exploit isolation seccomp landlock", 0, NULL)) return;
    const char *more = box_more(&ui->frame, &h), *label = pr.more ? tr("Hide the details") : tr("Details");
    if (pr.more) {
        float top = pf.y;
        for (const char *l = more; *l; l += strcspn(l, "\n"), l += *l == '\n') pref_para(pf.x, MIN(pf.w, 460), T_SMALL, ui->t->text2, arena_strndup(&ui->frame, l, strcspn(l, "\n"))), pf.y += 6;
        ui_access(ui, ID("box-said"), rect(pf.x, top, pf.w, pf.y - top), "label", more, NULL);
        pf.y += 6;
    }
    if (ui_button(ui, ID("box-more"), rect(pf.x, pf.y, ui_button_width(ui, IC_NONE, label, 0), 32), IC_NONE, label, 0)) pr.more = !pr.more;
    pf.y += 42;
}

// ── The page ────────────────────────────────────────────────────
static void allowed_section(void) {
    UI *ui = app.ui;
    pref_section("Pictures always load from", "People and newsletters you trust. Allow them from a letter, or here: an address, or @example.com for everybody there.");
    int n = sender_allowed_count();
    for (int i = 0; i < n; i++) {
        const char *who = sender_allowed_at(i);
        Rect r;
        ui_push_id(ui, ID("allowed-%s", who));
        bool drop = pref_row_as(NAMED, who, NULL, "pictures images allowed senders", 32, &r) && ui_icon_button(ui, ID("drop"), r, IC_CLOSE, tr("Ask again for this sender"), BTN_QUIET);
        ui_pop_id(ui);
        if (drop) { sender_allow(who, false); ui_repaint(ui); break; }
    }
    if (pf.needle) return;
    const char *add = tr("Add"), *example = tr("name@example.com");
    float bw = ui_button_width(ui, IC_NONE, add, 0);
    bool below = pf.w - bw - 8 < text_width_l(ui->d, ui_type(ui, T_BODY), example, -1) + 28; // large text in a narrow window: the example whole, the button under it
    Rect row = pref_block(below ? 84 : 44), in = rect(row.x, row.y + 6, MIN(320, below ? row.w : row.w - bw - 8), 32);
    Rect go = below ? rect(row.x, row.y + 46, bw, 32) : rect(in.x + in.w + 8, in.y, bw, 32);
    int f = pref_field(ID("allow-new"), in, &pr.allow, (FieldOpt){.placeholder = example, .type = T_BODY});
    pref_name(ID("allow-new"), in, tr("Address or domain"), tr("name@example.com or @example.com"));
    if (f & FIELD_CHANGED) pr.allow_error = NULL;
    if ((ui_button(ui, ID("allow-add"), go, IC_NONE, add, pr.allow.n ? 0 : BTN_DISABLED) || f & FIELD_ENTER) && pr.allow.n) {
        if ((pr.allow.p[0] == '@' && strchr(pr.allow.p, '.') && !strchr(pr.allow.p, ' ')) || addr_valid(pr.allow.p)) { sender_allow(pr.allow.p, true); pref_wipe(&pr.allow); }
        else pr.allow_error = "Write an address, or a domain with @ in front.";
    }
    pref_error(pr.allow_error);
}
void page_privacy(void) {
    UI *ui = app.ui;
    if (pgp_page()) return;
    static const char *const ask[] = {"Ask", "Always", "Never"};
    const char *items[] = {tr(ask[0]), tr(ask[1]), tr(ask[2])};
    pref_choice("Load pictures from the internet", "Loading them tells the sender that you opened the letter, when, and roughly where.", "remote images tracking pixels", items, 3, &cfg.images);
    pref_toggle("Check for withdrawn certificates", "Loads the whole list from whoever issued an S/MIME certificate. They see that someone looks, but not at whose.", "smime signature revoked revocation crl issuer authority", &cfg.withdrawn);
    pref_toggle("Clean links", "Takes out the parts of a link that only follow you around.", "tracking parameters utm", &cfg.clean_links);
    pref_choice("Confirm that a letter was read", "When a sender asks for it.", "read receipts mdn", items, 3, &cfg.receipts);
    if (cfg.images != 1) allowed_section();
    int n = blocked_count();
    pref_section("Blocked senders", n ? "Their letters go straight to spam." : "Nobody is blocked. Use “Block sender” in the menu of a letter.");
    for (int i = 0; i < n; i++) {
        const char *who = blocked_at(i);
        ui_push_id(ui, ID("blocked-%s", who));
        bool free_ = pref_button_as(NAMED, who, NULL, "blocked spam sender", IC_NONE, "Unblock", 0);
        ui_pop_id(ui);
        if (free_) { act_block(who, false); ui_repaint(ui); break; }
    }
    lock_section();
    pgp_section();
    box_row();
}
