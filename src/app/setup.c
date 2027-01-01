// The first run, and adding an account later. The form is an envelope: the
// address goes where an address goes, and in the corner the stamp of that
// address is engraved while it is being typed. When the account works, the
// stamp is cancelled.
#include "app/compose.h"
#include "app/prefs.h"
#include "app/shell.h"
#include "net/net.h"
#include "base/loop.h"
#include "crypto/crypto.h"
#include <math.h>
#include <pwd.h>
#include <time.h>
#include <unistd.h>

typedef enum { ST_ADDRESS, ST_SECRET, ST_WORK, ST_PAGE, ST_ASK, ST_DONE } Stage; // page: signing in goes on in the browser; ask: is this foreign server the right one?
typedef enum { HOW_PASSWORD, HOW_TOKEN, HOW_PAGE } How; // page: the server's own, in the browser (OAuth)
typedef enum { DO_LOOK, DO_PROBE, DO_PAGE } Doing;      // what the engine is at: which server and which ways in; password or token; the page
static struct {
    bool dialog;            // over the open app, not instead of it
    Stage stage;
    Buf email, name, secret, server, user;
    How how;
    bool chosen;            // by the person, not by what the server prefers
    int ways, way;          // WAY_*, what the server offers, 0: not known; the one that is being tried
    Doing doing, asked;     // asked: what the answer about a foreign server lets go on
    char found[256];        // the server, when it was found from the address
    bool at_secret;         // the keyboard is in the field for the password: it must not go from under hands that begin to type
    char looked[256];       // the server typed by hand that was looked at last
    bool renew;             // an account that signs in on the page has to do so again: go straight there
    bool named;             // the name was typed, not guessed: letters go out under it
    bool by_hand, tidy;     // tidy: focus the first field of this stage
    const char *error;      // about a field here; answers of the server are in probe
    SetupState *probe;      // filled by the engine; abandoned ones are kept until done
    char said[768];         // what went wrong, from the last try
    double step_since, done_at;
    int step, failed, account; // failed: the step the last try got to
    char host[256];         // the server that would get the password, on another domain than the address
    double asked_at;
    char seed[256], before[256]; // the stamp now, and the one it is fading from
    double seed_at;
    float height;
} su = {.secret.secret = true};

static const char *text(const Buf *b) { return b->p ? b->p : ""; }
static void set(Buf *b, const char *s) {
    if (b->p) wipe(b->p, b->cap);
    b->n = 0;
    if (b->p) b->p[0] = 0;
    if (s) buf_str(b, s);
}
static void go(Stage s) {
    su.stage = s;
    su.tidy = true;
    su.error = NULL;
    if (app.ui) ui_repaint(app.ui);
}

// ── Trying ──────────────────────────────────────────────────────
// The engine writes into the state until it is done, so an abandoned one lives on until then
static Vec(SetupState *) left_over;
static void sweep(void) {
    for (int i = left_over.n - 1; i >= 0; i--) if (left_over.v[i]->done) { free(left_over.v[i]); vec_del(&left_over, i); }
}
static void probe_drop(void) {
    if (su.probe) {
        account_sign_in_stop(su.probe); // does nothing to the other kinds
        vec_push(&left_over, su.probe);
    }
    su.probe = NULL;
    sweep();
}
static void leave_demo(void);
static const char *server(void) { return su.by_hand && su.server.n ? su.server.p : NULL; }
static int page_way(void) { return su.ways & WAY_BROWSER ? WAY_BROWSER : su.ways & WAY_CODE; }
static bool looking(void) { return su.probe && su.doing == DO_LOOK; }
static void start(Doing what, int way) {
    probe_drop();
    leave_demo();
    su.doing = what;
    su.probe = xcalloc(1, sizeof *su.probe);
    su.said[0] = 0;
    su.step = 0;
    su.step_since = now_s();
    if (what == DO_LOOK) { account_ways(text(&su.email), server(), su.probe); return; }
    su.way = way;
    if (what == DO_PAGE) { account_sign_in(text(&su.email), server(), way, su.probe); go(ST_PAGE); return; }
    go(ST_WORK);
    account_probe(text(&su.email), server(), su.by_hand && su.user.n ? su.user.p : NULL, text(&su.secret), su.how == HOW_TOKEN, su.probe); // no name: the engine tries the address and what stands before the @
}
// The address is written: which server is it, and how does it let people in? That comes before the
// password, so a mistyped address or a foreign server shows before anything is given away
static void look(void) {
    su.ways = 0;
    su.how = HOW_PASSWORD;
    su.chosen = su.at_secret = false;
    su.found[0] = 0;
    start(DO_LOOK, 0);
}
static bool looked; // the made-up mailbox is there because someone wanted to look around
static Vec(Draft) before; // letters that were begun before that, by an address that was clicked: they come back as they were, without anything of the demo
static void demo_forgotten(void *unused) { (void)unused; windows_close(), reader_forget(); }
static void leave_demo(void) { // it never goes online, so it goes when a real account is tried
    if (!looked) return;
    looked = false;
    compose_let_go(); // and what was written in it: to made-up people, from a made-up address
    event_form_shut();
    contact_form_shut();
    mail_shutdown();
    demo_home_end();
    app.demo = false;
    app.thread = 0;
    app.selected.n = 0;
    loop_post(demo_forgotten, NULL);
    mail_init(false);
    sent_check(), closed_check();
    for (int i = 0; i < before.n; i++) compose_open(&before.v[i]);
    vec_free(&before);
    app.query.account = 0;
    app.query.box = SMART_ALL_INBOXES;
    su.dialog = account_count() > 0;
}
static void host_of(const char *url, char *out, size_t n) {
    const char *h = strstr(url, "://");
    h = h ? h + 3 : url;
    snprintf(out, n, "%.*s", (int)strcspn(h, "/:?#"), h);
}
static void take_ways(const SetupState *r) {
    su.ways = r->ways;
    if (!su.by_hand) host_of(r->url, su.found, sizeof su.found);
    if (!su.chosen && !su.secret.n && !su.at_secret && page_way()) su.how = HOW_PAGE;
    if (su.how == HOW_PAGE && !page_way()) su.how = HOW_PASSWORD;
}
static void probe_finish(void) {
    SetupState r = *su.probe;
    Doing was = su.doing;
    probe_drop();
    if (r.needs_ok && r.host[0]) { // nothing was sent there yet
        if (was == DO_LOOK && su.stage != ST_ADDRESS) return; // asked when it comes to signing in
        memcpy(su.host, r.host, sizeof su.host);
        su.asked = was;
        su.asked_at = now_s();
        go(ST_ASK);
        return;
    }
    if (was == DO_LOOK) {
        if (r.ok) take_ways(&r);
        if (su.stage != ST_ADDRESS) { if (app.ui) ui_repaint(app.ui); return; } // it came late, or was about a server typed by hand
        if (r.ok && su.renew && page_way()) start(DO_PAGE, page_way());
        else if (r.ok) go(ST_SECRET);
        else { // most often the address has a slip in it, so that is where one stays
            snprintf(su.said, sizeof su.said, "%s", r.text[0] ? r.text : tr("The server gave no answer. Check the connection and try again."));
            su.tidy = true;
        }
        return;
    }
    if (!r.ok) {
        snprintf(su.said, sizeof su.said, "%s", r.text[0] ? r.text : tr("The server gave no answer. Check the connection and try again."));
        su.failed = r.step;
        go(ST_SECRET);
        return;
    }
    if (was == DO_PAGE) su.account = account_add(text(&su.email), text(&su.name), r.url, NULL, NULL, true); // the engine keeps what the server gave
    else su.account = account_add(text(&su.email), text(&su.name), r.url, su.by_hand && su.user.n ? su.user.p : NULL, text(&su.secret), su.how == HOW_TOKEN);
    set(&su.secret, NULL);
    su.done_at = now_s();
    go(ST_DONE);
}

// ── Coming and going ────────────────────────────────────────────
static void fresh(bool dialog) {
    probe_drop();
    set(&su.email, NULL); set(&su.secret, NULL); set(&su.server, NULL); set(&su.user, NULL);
    su.by_hand = su.named = su.chosen = su.renew = su.at_secret = false;
    su.how = HOW_PASSWORD;
    su.ways = 0;
    su.said[0] = su.seed[0] = su.before[0] = su.found[0] = su.looked[0] = 0;
    su.account = 0;
    su.dialog = dialog;
    if (!su.name.n) { // the name this computer knows
        struct passwd *pw = getpwuid(getuid());
        if (pw && pw->pw_uid >= 1000 && pw->pw_gecos) buf_add(&su.name, pw->pw_gecos, strcspn(pw->pw_gecos, ","));
    }
    go(ST_ADDRESS);
}
void setup_dialog(void) {
    fresh(true);
    app.settings_open = false;
    app.setup_open = true;
}
void setup_again(int account) {
    Account *a = account_get(account);
    if (!a) return;
    setup_dialog();
    set(&su.email, a->email);
    set(&su.name, a->name);
    su.renew = a->oauth;
    if (a->oauth) look();
    else go(ST_SECRET);
}
static void leave(void) {
    app.setup_open = false;
    set(&su.secret, NULL);
    probe_drop();
}
static void open_inbox(void) {
    Mailbox *b = su.account ? box_role(su.account, ROLE_INBOX) : NULL;
    leave();
    go_box(b && account_count() == 1 ? b->id : SMART_ALL_INBOXES);
}
static void look_around(void) {
    leave();
    for (int i = 0; i < app.composers.n; i++) {
        Draft d;
        if (app.composers.v[i]->dead) continue;
        letter_collect(app.composers.v[i]);
        draft_copy(&d, &app.composers.v[i]->d);
        vec_push(&before, d);
    }
    mail_shutdown();
    settings_flush();
    demo_home_begin();
    settings_anew();
    app.demo = looked = true;
    mail_init(true);
    app.thread = 0;
    go_box(account_count() == 1 && box_role(account_at(0)->id, ROLE_INBOX) ? box_role(account_at(0)->id, ROLE_INBOX)->id : SMART_ALL_INBOXES);
}

// ── The stamp being engraved ────────────────────────────────────
// Each letter changes the engraving, and the further the address is written,
// the further down the plate is cut: done when it is a whole address.
static float written(const char *s) {
    const char *at = strchr(s, '@');
    if (!*s) return 0;
    if (addr_valid(s) && at && strchr(at, '.') && strlen(strrchr(at, '.')) > 2) return 1;
    float n = (float)strlen(s);
    return at ? .55f + .3f * (1 - expf(-(float)strlen(at) / 6)) : .12f + .4f * (1 - expf(-n / 7));
}
static void letters_of(const char *email, char out[12]) {
    Addr a = {(char *)(su.stage >= ST_SECRET ? text(&su.name) : ""), (char *)email};
    out[0] = 0;
    if (*email) addr_letters(&a, out);
}
static void stamp(Rect r) {
    UI *ui = app.ui;
    char now[256];
    snprintf(now, sizeof now, "%s", text(&su.email));
    now[strcspn(now, " ")] = 0;
    for (char *c = now; *c; c++) if (*c >= 'A' && *c <= 'Z') *c += 32;
    if (strcmp(now, su.seed)) {
        memcpy(su.before, su.seed, sizeof su.before);
        memcpy(su.seed, now, sizeof su.seed);
        su.seed_at = ui->now;
    }
    float target = written(su.seed), cut = ui_anim(ui, ID("engraved"), target, .28f);
    const char *shown = *su.seed ? su.seed : su.before; // erased: the last one goes up again
    ui_access(ui, ID("stamp"), r, "image", tr("Your stamp"), su.seed);
    // Where a stamp belongs, on an envelope that has none yet
    if (cut < .995f) {
        Color c = ui->t->text3;
        for (int side = 0; side < 4; side++) {
            float len = side & 1 ? r.h : r.w;
            int n = (int)roundf(len / 9);
            for (int i = 0; i < n; i++) {
                float a = ((float)i + .25f) * len / (float)n, b = a + len / (float)n * .5f;
                if (side == 0) dl_line(ui->d, r.x + a, r.y + .5f, r.x + b, r.y + .5f, 1, c);
                if (side == 1) dl_line(ui->d, r.x + r.w - .5f, r.y + a, r.x + r.w - .5f, r.y + b, 1, c);
                if (side == 2) dl_line(ui->d, r.x + a, r.y + r.h - .5f, r.x + b, r.y + r.h - .5f, 1, c);
                if (side == 3) dl_line(ui->d, r.x + .5f, r.y + a, r.x + .5f, r.y + b, 1, c);
            }
        }
        if (cut < .01f) {
            const char *yours = tr("Your stamp");
            Type t = pref_fit(yours, r.w - 24, T_SMALL, false);
            float in = t == T_TINY ? 8 : 12;
            dl_paragraph(ui->d, ui_type(ui, t), rect(r.x + in, r.y + 12, r.w - 2 * in, r.h), pref_line(t), 0, ui->t->text2, yours, -1);
        }
    }
    if (cut < .005f) return;
    float cancel = su.stage == ST_DONE ? (ui->reduce_motion ? 1 : ui_ease((float)CLAMP((ui->now - su.done_at - .25) / .3, 0, 1))) : 0;
    if (su.stage == ST_DONE && cancel < 1) ui_repaint(ui);
    char letters[12];
    bool dark = app_dark();
    float edge = r.y - 6 + (r.h + 12) * cut, fade = ui->reduce_motion ? 1 : (float)CLAMP((ui->now - su.seed_at) / .16, 0, 1);
    if (cut < .995f) dl_push_clip(ui->d, rect(r.x - 20, r.y - 20, r.w + 40, edge - r.y + 20), 0);
    if (fade < 1 && *su.before && *su.seed) {
        letters_of(su.before, letters);
        dl_stamp(ui->d, r, su.before, letters, 0, 0, NULL, dark);
        ui_repaint(ui);
    }
    letters_of(shown, letters);
    if (fade < 1 && *su.before) dl_push_alpha(ui->d, fade);
    dl_stamp(ui->d, r, shown, letters, cancel, su.stage == ST_DONE ? time(NULL) : 0, NULL, dark);
    if (fade < 1 && *su.before) dl_pop_alpha(ui->d);
    if (cut < .995f) {
        dl_pop_clip(ui->d);
        dl_rect(ui->d, rect(r.x - 4, edge - 1, r.w + 8, 2), ui->t->accent_line, 1); // the graver
    }
}

static int field(Id id, Rect r, Buf *b, FieldOpt o) { // Esc gives up a dialog; the welcome stays
    int f = ui_field(app.ui, id, r, b, o);
    if (f & FIELD_ESC && su.dialog) app.setup_open = false;
    return f;
}

// ── The parts of the form ───────────────────────────────────────
static int labelled(const char *key, const char *label, Buf *b, FieldOpt o, float x, float w, float *y) {
    UI *ui = app.ui;
    float lh = pref_line(T_SMALL);
    ui_text(ui, rect(x, *y, w, lh), T_SMALL, ui->t->text2, -1, tr(label));
    ui_access(ui, ID("%s-label", key), rect(x, *y, w, lh), "label", tr(label), NULL);
    *y += lh + 4;
    o.type = T_BODY;
    Id id = ID("%s", key);
    int f = field(id, rect(x, *y, w, 36), b, o);
    pref_name(id, rect(x, *y, w, 36), tr(label), o.placeholder);
    *y += 36 + 12;
    return f;
}
static float para(float x, float y, float w, Type t, Color c, const char *s) {
    UI *ui = app.ui;
    return dl_paragraph(ui->d, ui_type(ui, t), rect(x, y, w, 4000), pref_line(t), 0, c, s, -1);
}
// Something went wrong: a sign, what it is and what to do
static void trouble(const char *s, float x, float w, float *y) {
    UI *ui = app.ui;
    ui_access(ui, ID("setup-trouble"), rect(x, *y, w, 20), "alert", s, NULL);
    dl_icon(ui->d, IC_WARNING, x, *y + (pref_line(T_BODY) - 16) / 2, 16, ui->t->danger);
    *y += para(x + 24, *y, w - 24, T_BODY, ui->t->text, s) + 16;
}
static bool primary(const char *key, const char *label, float x, float y, float *w) {
    UI *ui = app.ui;
    *w = MAX(104, ui_button_width(ui, IC_NONE, label, BTN_PRIMARY));
    return ui_button(ui, ID("%s", key), rect(x, y, *w, 36), IC_NONE, label, BTN_PRIMARY);
}
static void address_line(float x, float w, float *y, bool edit) {
    UI *ui = app.ui;
    float h = pref_line(T_TITLE) + 12;
    if (edit) {
        Id id = ID("setup-email");
        int n;
        Event *ev = ui_events(ui, &n);
        for (int i = 0; i < n && !su.tidy; i++) su.tidy = ev[i].type == EV_TEXT && !ui_typing(ui); // typing finds its field
        if (su.tidy) { ui_focus(ui, id); su.tidy = false; }
        int f = field(id, rect(x, *y, w, h), &su.email, (FieldOpt){.placeholder = tr("name@example.com"), .borderless = true, .type = T_TITLE});
        pref_name(id, rect(x, *y, w, h), tr("Your email address"), tr("An address looks like this: name@example.com."));
        if (f & FIELD_CHANGED) {
            su.error = NULL, su.said[0] = 0;
            su.renew = false;
            if (looking()) probe_drop();
        }
        bool focus = ui_has_focus(ui, id);
        bool light = focus && !su.error && ui->t->accent_line != ui->t->accent; // yellow alone is too faint there: a dark line carries it, as in every field
        dl_rect(ui->d, rect(x, *y + h, w, focus && !light ? 2 : 1), su.error ? ui->t->danger : light ? ui->t->accent_line : focus ? ui->t->accent : ui->t->text3, 0);
        if (light) dl_rect(ui->d, rect(x, *y + h + 1, w, 2), ui->t->accent, 0);
        if (f & FIELD_ENTER) {
            if (addr_valid(text(&su.email))) look();
            else su.error = "An address looks like this: name@example.com.";
        }
    } else {
        ui_text(ui, rect(x, *y, w, h), T_TITLE, ui->t->text, -1, text(&su.email));
        dl_rect(ui->d, rect(x, *y + h, w, 1), ui->t->line, 0);
    }
    *y += h + 12;
}

// ── The stages, each returns where it ends ──────────────────────
static void by_hand(void) {
    probe_drop();
    su.by_hand = true;
    su.said[0] = 0;
    su.failed = 0;
    set(&su.server, NULL);
    go(ST_SECRET);
}
static bool go_alone(float x, float w, bool say, float *y) { // nothing else helps while the desktop is silent
    UI *ui = app.ui;
    if (!proxy_unsure()) return false;
    if (say) *y += para(x, *y, w, T_SMALL, ui->t->text, tr("Your desktop does not say whether there is a proxy. Fosta waits, so that nothing goes past one.")) + 12;
    const char *alone = tr("Connect without one");
    const bool yes = ui_button(ui, ID("setup-alone"), rect(x, *y, ui_button_width(ui, IC_NONE, alone, 0), 36), IC_NONE, alone, 0);
    *y += 48;
    if (yes) http_without_proxy();
    return yes;
}
static float stage_address(float x, float y, float w) {
    UI *ui = app.ui;
    address_line(x, w, &y, true);
    if (su.stage != ST_ADDRESS) return y + 80;
    bool busy = looking();
    const char *at = strchr(text(&su.email), '@');
    if (busy) {
        ui_spinner(ui, x + 8, y + pref_line(T_SMALL) / 2, 6, ui->t->text2);
        const char *line = arena_printf(&ui->frame, tr("Looking for the mail server of %s"), at ? at + 1 : "");
        ui_access(ui, ID("setup-looking"), rect(x + 24, y, w - 24, 20), "status", line, NULL);
        y += para(x + 24, y, w - 24, T_SMALL, ui->t->text2, line) + 20;
    } else if (su.said[0]) { y += 4; trouble(su.said, x, w, &y); }
    else y += para(x, y, w, T_SMALL, su.error ? ui->t->danger : ui->t->text2, su.error ? tr(su.error) : tr("The address you write mail with.")) + 20;
    float bw = 0;
    if (go_alone(x, w, busy, &y) && !busy) look();
    if (!busy && primary("setup-next", su.said[0] ? tr("Try again") : tr("Continue"), x, y, &bw)) {
        if (addr_valid(text(&su.email))) look();
        else { su.error = "An address looks like this: name@example.com."; su.tidy = true; }
    }
    const char *cancel = tr("Cancel"), *hand = tr("Set up by hand");
    float at_x = x + (bw ? bw + 8 : 0);
    if (!busy && su.said[0]) {
        float hw = ui_button_width(ui, IC_NONE, hand, 0);
        if (ui_button(ui, ID("setup-hand"), rect(at_x, y, hw, 36), IC_NONE, hand, 0)) by_hand();
        at_x += hw + 8;
    }
    if ((su.dialog || busy) && ui_button(ui, ID("setup-cancel"), rect(at_x, y, ui_button_width(ui, IC_NONE, cancel, busy ? 0 : BTN_QUIET), 36), IC_NONE, cancel, busy ? 0 : BTN_QUIET)) {
        if (busy) { probe_drop(); su.tidy = true; }
        else leave();
    }
    if (busy && !proxy_unsure() && now_s() - su.step_since > 6) go(ST_SECRET); // slow: nobody has to wait for it, it goes on behind
    return y + 36;
}
static float stage_secret(float x, float y, float w) {
    UI *ui = app.ui;
    const Keeping *k = keeping();
    address_line(x, w, &y, false);
    y += 4;
    if (su.said[0]) trouble(su.said, x, w, &y);
    go_alone(x, w, !su.said[0], &y);
    bool enter = false;
    int way = page_way();
    if (su.tidy) {
        ui_focus(ui, !su.name.n && !su.said[0] ? ID("setup-name") : su.by_hand && (!su.server.n || (su.said[0] && su.failed < 2)) ? ID("setup-server")
                   : su.how == HOW_PAGE ? ID("setup-sign-in") : ID("setup-secret"));
        su.tidy = false;
    }
    int nf = labelled("setup-name", "Your name", &su.name, (FieldOpt){.placeholder = tr("As people should see it")}, x, w, &y);
    if (nf & FIELD_CHANGED) su.named = true;
    if (nf & FIELD_ENTER) {
        if (su.secret.n) enter = true;
        else ui_focus(ui, su.by_hand ? ID("setup-server") : su.how == HOW_PAGE ? ID("setup-sign-in") : ID("setup-secret"));
    }
    if (su.by_hand) {
        int sf = labelled("setup-server", "Server", &su.server, (FieldOpt){.placeholder = "mail.example.com"}, x, w, &y);
        if (sf & FIELD_ENTER) {
            if (su.secret.n) enter = true;
            else ui_focus(ui, su.how == HOW_PAGE ? ID("setup-sign-in") : ID("setup-secret"));
        }
        if (sf & FIELD_BLUR && su.server.n && strcmp(su.looked, su.server.p)) { // does this one have a page of its own?
            snprintf(su.looked, sizeof su.looked, "%s", su.server.p);
            char said[sizeof su.said];
            memcpy(said, su.said, sizeof said);
            start(DO_LOOK, 0);
            memcpy(su.said, said, sizeof said);
        }
    }
    // The server's own page comes first where there is one: then no password ever comes near this program
    const char *kinds[3];
    How hows[3];
    int kn = 0, at = 0;
    if (way) { kinds[kn] = way == WAY_BROWSER ? tr("Browser") : tr("Code"); hows[kn++] = HOW_PAGE; }
    kinds[kn] = tr("Password"); hows[kn++] = HOW_PASSWORD;
    kinds[kn] = tr("Access token"); hows[kn++] = HOW_TOKEN;
    for (int i = 0; i < kn; i++) if (hows[i] == su.how) at = i;
    float kw = 0;
    TextStyle small = ui_type(ui, T_BODY);
    for (int i = 0; i < kn; i++) kw = MAX(kw, text_width_l(ui->d, small, kinds[i], -1));
    Rect kr = rect(x, y, MIN((float)kn * (kw + 28), w), 32);
    if (ui_segmented(ui, ID("setup-kind"), kr, kinds, kn, &at)) { su.how = hows[at]; su.chosen = true; su.error = NULL; }
    ui_access(ui, ID("setup-kind"), kr, "tablist", tr("How to sign in"), kinds[at]);
    y += 32 + 8;
    bool page = su.how == HOW_PAGE;
    if (page) {
        y += para(x, y, w, T_BODY, ui->t->text, way == WAY_BROWSER ? tr("The sign-in page of your mail server opens in your browser. Fosta never sees your password.")
                                              : tr("You sign in on the page of your mail server and confirm a code there. Fosta never sees your password.")) + 12;
    } else {
        int f = field(ID("setup-secret"), rect(x, y, w, 36), &su.secret, (FieldOpt){.placeholder = su.how == HOW_TOKEN ? tr("Paste the token") : tr("Password or app password"), .password = true, .select_all_on_focus = true, .type = T_BODY});
        su.at_secret = ui_has_focus(ui, ID("setup-secret"));
        pref_name(ID("setup-secret"), rect(x, y, w, 36), su.how == HOW_TOKEN ? tr("Access token") : tr("Password"), su.how == HOW_TOKEN ? tr("Paste the token") : tr("Password or app password"));
        enter |= f & FIELD_ENTER;
        if (f & FIELD_CHANGED) su.error = NULL;
        y += 36 + 6;
        if (su.error) y += para(x, y, w, T_SMALL, ui->t->danger, tr(su.error)) + 4;
        else y += para(x, y, w, T_SMALL, ui->t->text2, su.how == HOW_TOKEN ? tr("Your mail provider gives out tokens in the security settings of your account.")
                       : tr("If you sign in with a second step, make an app password in the settings of your account and use it here.")) + 4;
        y += 8;
        if (su.by_hand) enter |= labelled("setup-user", "User name, if another", &su.user, (FieldOpt){.placeholder = text(&su.email)}, x, w, &y) & FIELD_ENTER; // behind the password: where few need it nobody types that into it by mistake, for all to read
    }
    // Where it will be kept, plainly
    const char *kept = !k->known ? " " : page ? arena_printf(&ui->frame, "%s %s", tr("Fosta gets a permission instead, which you can take back at your mail server."), keeping_text())
                     : arena_printf(&ui->frame, "%s %s", keeping_text(), tr("It is sent only to your mail server."));
    dl_icon(ui->d, IC_LOCK, x, y + (pref_line(T_SMALL) - 16) / 2, 16, ui->t->text2);
    y += para(x + 24, y, w - 24, T_SMALL, ui->t->text2, kept) + 20;
    if (!k->known) y += 2 * pref_line(T_SMALL); // room for what will stand there, or the buttons below would move away from under the pointer
    float bw;
    if (primary("setup-sign-in", !page ? tr("Sign in") : way == WAY_BROWSER ? tr("Open the sign-in page") : tr("Get a code"), x, y, &bw) || enter) {
        if (su.by_hand && !su.server.n) ui_focus(ui, ID("setup-server"));
        else if (page) start(DO_PAGE, way);
        else if (!su.secret.n) { su.error = su.how == HOW_TOKEN ? "Paste the token first." : "Enter your password first."; ui_focus(ui, ID("setup-secret")); }
        else start(DO_PROBE, 0);
    }
    const char *back = tr("Another address");
    if (ui_button(ui, ID("setup-back"), rect(x + bw + 8, y, ui_button_width(ui, IC_NONE, back, BTN_QUIET), 36), IC_NONE, back, BTN_QUIET)) { probe_drop(); su.said[0] = 0; su.by_hand = false; go(ST_ADDRESS); }
    return y + 36;
}
// A server that takes the call and says nothing: the wait can be long, and nobody should have to wonder
static void silence(float x, float w, float *y) {
    if (!su.probe || su.probe->done || now_s() - su.step_since < 10 || proxy_unsure()) return; // then it is not the server
    UI *ui = app.ui;
    const char *at = strrchr(text(&su.email), '@'), *where = server() ? server() : su.found[0] ? su.found : at ? at + 1 : "";
    const char *line = arena_printf(&ui->frame, tr("%s does not answer yet."), where);
    float h = para(x, *y, w, T_SMALL, ui->t->warn, line);
    ui_access(ui, ID("setup-silence"), rect(x, *y, w, h), "status", line, NULL);
    *y += h + 8;
}
static float stage_work(float x, float y, float w) {
    UI *ui = app.ui;
    const char *at = strchr(text(&su.email), '@');
    const char *where = su.by_hand && su.server.n ? su.server.p : at ? at + 1 : "";
    address_line(x, w, &y, false);
    y += 8;
    // Each step stays for a moment, so that it can be read
    int step = su.probe ? CLAMP(su.probe->done && su.probe->ok ? 3 : su.probe->step, 0, 3) : 3;
    if (step > su.step && now_s() - su.step_since > .35) su.step++, su.step_since = now_s();
    const char *const lines[] = {
        arena_printf(&ui->frame, su.by_hand && su.server.n ? tr("Looking at %s") : tr("Looking for the mail server of %s"), where),
        tr("Connecting, and checking that the server is genuine"), tr("Signing in")};
    float lh = MAX(28, pref_line(T_BODY) + 8);
    for (int i = 0; i < COUNT(lines); i++) {
        bool done = i < su.step, now = i == su.step;
        if (done) dl_icon(ui->d, IC_CHECK, x, y + (lh - 18) / 2, 18, ui->t->ok);
        else if (now) ui_spinner(ui, x + 9, y + lh / 2, 7, ui->t->text);
        ui_text(ui, rect(x + 30, y, w - 30, lh), T_BODY, now ? ui->t->text : done ? ui->t->text2 : ui->t->text3, -1, lines[i]);
        y += lh;
        if (now) silence(x + 30, w - 30, &y);
    }
    y += 20;
    go_alone(x, w, true, &y);
    const char *stop = tr("Cancel");
    if (ui_button(ui, ID("setup-stop"), rect(x, y, ui_button_width(ui, IC_NONE, stop, 0), 36), IC_NONE, stop, 0) || ui_key(ui, KEY_ESC, 0)) { probe_drop(); go(ST_SECRET); return y + 36; }
    ui_repaint_in(ui, .1);
    if (su.probe && su.probe->done && (!su.probe->ok || su.step >= 3)) probe_finish();
    return y + 36;
}
// The rest happens in the browser. This side says so, and has a way back
static void waiting(float x, float w, float *y, const char *line) {
    UI *ui = app.ui;
    float lh = pref_line(T_SMALL);
    ui_spinner(ui, x + 8, *y + lh / 2, 6, ui->t->text2);
    ui_access(ui, ID("setup-waiting"), rect(x + 24, *y, w - 24, lh), "status", line, NULL);
    *y += para(x + 24, *y, w - 24, T_SMALL, ui->t->text2, line) + 20;
}
static float stage_page(float x, float y, float w) {
    UI *ui = app.ui;
    const SetupState *p = su.probe;
    address_line(x, w, &y, false);
    y += 4;
    const char *stop = tr("Cancel");
    float sw = ui_button_width(ui, IC_NONE, stop, 0), bx = x;
    if (!p || !p->visit[0]) {
        waiting(x, w, &y, p && p->step >= 2 ? tr("Signing in") : tr("Asking the server for its sign-in page"));
        silence(x + 24, w - 24, &y);
        go_alone(x, w, true, &y);
    }
    else if (!p->code[0]) {
        y += para(x, y, w, T_BODY, ui->t->text, tr("The sign-in page is open in your browser. When you have signed in there, Fosta goes on by itself.")) + 16;
        waiting(x, w, &y, tr("Waiting for you to sign in"));
        const char *open = tr("Open the page again"), *code = tr("Use a code instead");
        float ow = ui_button_width(ui, IC_NONE, open, 0), cw = ui_button_width(ui, IC_NONE, code, BTN_QUIET);
        if (ui_button(ui, ID("setup-visit"), rect(bx, y, ow, 36), IC_NONE, open, 0)) open_uri(p->visit, NULL);
        bx += ow + 8;
        if (su.ways & WAY_CODE && bx + sw + 8 + cw <= x + w && ui_button(ui, ID("setup-code-way"), rect(bx + sw + 8, y, cw, 36), IC_NONE, code, BTN_QUIET)) { start(DO_PAGE, WAY_CODE); return y + 36; }
    } else {
        y += para(x, y, w, T_BODY, ui->t->text, tr("Open the page, sign in and check that it shows this code. If it asks for one, type this in.")) + 12;
        // Large, because it may be read from here and typed on another device
        float ch = pref_line(T_HERO) + 24, tw = text_width_l(ui->d, ui_type(ui, T_HERO), p->code, -1);
        Rect box = rect(x, y, MIN(tw + 40 + 48, w), ch);
        dl_rect(ui->d, box, ui->t->hover, 6);
        ui_text(ui, rect(x + 20, y, box.w - 68, ch), T_HERO, ui->t->text, -1, p->code);
        ui_access(ui, ID("setup-code"), rect(x + 20, y, box.w - 68, ch), "label", p->code, NULL);
        if (ui_icon_button(ui, ID("setup-copy"), rect(x + box.w - 44, y + (ch - 32) / 2, 32, 32), IC_COPY, tr("Copy the code"), BTN_QUIET)) {
            clip_set((ClipItem[]){{"text/plain;charset=utf-8", p->code, strlen(p->code)}, CLIP_SECRET}, 2);
            ui_toast(ui, tr("Copied"), NULL, NULL, NULL);
        }
        y += ch + 12;
        if (p->url[0]) y += para(x, y, w, T_SMALL, ui->t->text2, arena_printf(&ui->frame, tr("On another device the page is %s"), p->url)) + 12;
        waiting(x, w, &y, tr("Waiting for you to sign in"));
        float ow;
        if (primary("setup-visit", tr("Open the page"), bx, y, &ow)) open_uri(p->visit, NULL);
        bx += ow + 8;
    }
    if (ui_button(ui, ID("setup-stop"), rect(bx, y, sw, 36), IC_NONE, stop, 0) || ui_key(ui, KEY_ESC, 0)) { probe_drop(); go(ST_SECRET); return y + 36; }
    ui_repaint_in(ui, .2);
    if (su.probe && su.probe->done) probe_finish();
    return y + 36;
}
// The name of the server, whole: a name cut short could look like another one
static float host_name(float x, float y, float w, const char *host) {
    UI *ui = app.ui;
    char lines[600];
    size_t n = 0;
    float used = 0;
    TextStyle st = ui_type(ui, T_HERO);
    const char *end = host + strlen(host);
    for (const char *p = host; p < end && n + 8 < sizeof lines;) { // new lines after a dot, or where it must be
        const char *q = p;
        while (q < end && *q != '.') q++;
        if (q < end) q++;
        float part = text_width_l(ui->d, st, p, (int)(q - p));
        if (used > 0 && used + part > w) { lines[n++] = '\n'; used = 0; }
        for (; p < q && n + 8 < sizeof lines; p++) {
            u8 c = (u8)*p;
            char shown = c > 32 && c < 127 ? (char)c : '?'; // names from DNS are plain letters; nothing else may pose as them
            float cw = text_width_l(ui->d, st, &shown, 1);
            if (used > 0 && used + cw > w) { lines[n++] = '\n'; used = 0; }
            lines[n++] = shown;
            used += cw;
        }
    }
    lines[n] = 0;
    ui_access(ui, ID("setup-host"), rect(x, y, w, 36), "label", host, NULL);
    return para(x, y, w, T_HERO, ui->t->text, arena_strndup(&ui->frame, lines, n));
}
static float stage_ask(float x, float y, float w) {
    UI *ui = app.ui;
    const char *at = strrchr(text(&su.email), '@'), *domain = at ? at + 1 : "";
    y += host_name(x, y, w, su.host) + 12;
    dl_rect(ui->d, rect(x, y, w, 1), ui->t->line, 0);
    y += 16;
    y += para(x, y, w, T_BODY, ui->t->text, arena_printf(&ui->frame, su.asked == DO_PAGE ? tr("You would sign in on this server. It is not part of %s, the domain of your address.")
                                              : tr("This server is not part of %s, the domain of your address, and it would get your password."), domain)) + 8;
    y += para(x, y, w, T_BODY, ui->t->text2, tr("If you know the name, for example from your mail provider, it is fine. If you do not, set the server up by hand or ask whoever gave you the address. Your password has not been sent.")) + 24;
    // The safe answer comes first, has the keyboard and the colour. The other one waits for a moment,
    // so that a click or a key that was meant for something else does not give the password away
    bool wait = now_s() - su.asked_at < .8;
    if (wait) ui_repaint_in(ui, .1);
    float bw;
    if (su.tidy) { ui_focus(ui, ID("setup-by-hand")); su.tidy = false; }
    // After a click no button shows the keyboard, and then a button does not take Enter: it is this one's all the same,
    // unless Tab has gone to the other
    bool hand = primary("setup-by-hand", tr("Set up by hand"), x, y, &bw);
    if ((ui_key(ui, KEY_ENTER, 0) || hand) && !wait) {
        by_hand();
        ui_focus(ui, ID("setup-server"));
        su.tidy = false;
        return y + 36;
    }
    const char *use = tr("Use this server");
    float uw = ui_button_width(ui, IC_NONE, use, 0);
    bool below_ = x + bw + 8 + uw > x + w;
    if (ui_button(ui, ID("setup-accept"), below_ ? rect(x, y + 44, uw, 36) : rect(x + bw + 8, y, uw, 36), IC_NONE, use, wait ? BTN_DISABLED : 0)) {
        account_accept_host(text(&su.email), su.host);
        if (su.asked == DO_LOOK) { go(ST_ADDRESS); su.tidy = false; }
        start(su.asked, su.way);
    }
    return y + (below_ ? 80 : 36);
}
static float stage_done(float x, float y, float w) {
    UI *ui = app.ui;
    Account *a = account_get(su.account);
    address_line(x, w, &y, false);
    y += 8;
    if (a && su.named) for (int i = 0; i < a->identities.n; i++) { // the server may know the person under another name
        Identity id = a->identities.v[i];
        if (!str_ieq(id.email, a->email) || !id.id) continue;
        su.named = false;
        if (!str_eq(id.name, su.name.p) && su.name.n) { id.name = su.name.p; account_save_identity(a->id, &id); }
        break;
    }
    float v = a ? (float)a->sync : 1;
    const char *line = a && a->state == ACC_ERROR && a->error ? a->error : v >= 1 ? tr("Your mail is here.") : tr("Your letters are arriving. You can start reading; the rest follows.");
    y += para(x, y, w, T_BODY, ui->t->text, line) + 12;
    if (a && a->unsaved) trouble(arena_printf(&ui->frame, "%s %s", a->unsaved, tr("The password is not saved, so Fosta will ask for it again at the next start.")), x, w, &y);
    if (v < 1) { ui_progress(ui, rect(x, y, w, 4), v > 0 ? v : -1); ui_repaint_in(ui, .2); }
    y += 4 + 20;
    float bw;
    if (primary("setup-open", tr("Open the inbox"), x, y, &bw) || ui_key(ui, KEY_ENTER, 0)) { open_inbox(); return y + 36; }
    const char *bring = tr("Import from another program");
    float iw = ui_button_width(ui, IC_NONE, bring, BTN_QUIET);
    bool under = bw + 8 + iw > w; // the old letters, for whoever comes from elsewhere
    if (ui_button(ui, ID("setup-bring"), under ? rect(x - 12, y + 44, iw, 36) : rect(x + bw + 8, y, iw, 36), IC_NONE, bring, BTN_QUIET)) bring_choose();
    if (under) y += 44;
    return y + 36;
}

// Draws the envelope's contents; returns the height it needs
static float envelope(Rect e) {
    UI *ui = app.ui;
    static const char *const titles[] = {"Welcome to Fosta", "Hello, %s", "One moment", "Continue in your browser", "Is this your mail server?", "You have post"};
    static const char *const again[] = {"Another account", "Hello, %s", "One moment", "Continue in your browser", "Is this your mail server?", "You have post"};
    bool narrow = e.w < 560;
    float pad = narrow ? 24 : 40, sw = narrow ? 80 : 128, sh = roundf(sw * 1.2f);
    Rect st = rect(e.x + e.w - pad - sw, e.y + pad - 4, sw, sh);
    float tw = st.x - e.x - pad - 24, y = e.y + pad - 4;
    // The sender's corner says what this is
    Type big = narrow ? T_TITLE : T_HERO;
    const char *title = tr((su.dialog ? again : titles)[su.stage]);
    if (su.stage == ST_SECRET) {
        char first[64];
        snprintf(first, sizeof first, "%.*s", (int)strcspn(text(&su.name), " "), text(&su.name));
        title = *first ? arena_printf(&ui->frame, title, first) : tr("Sign in");
    }
    ui_access(ui, ID("setup-title"), rect(e.x + pad, y, tw, 36), "heading", title, NULL);
    y += para(e.x + pad, y, tw, pref_fit(title, tw, big, false), ui->t->text, title) + 8;
    const char *under = su.stage == ST_ADDRESS ? tr("Every address has a stamp of its own. Write yours and watch it being engraved.") : su.stage == ST_SECRET ? su.found[0] ? arena_printf(&ui->frame, tr("Your mail server: %s"), su.found) : tr("Fosta finds your mail server by itself.") : NULL;
    if (su.stage == ST_SECRET && su.by_hand) under = tr("Say where your mail server is.");
    if (under) y += para(e.x + pad, y, MIN(tw, 380), T_BODY, ui->t->text2, under);
    stamp(st);
    // The address goes below and to the right of it, as on every envelope
    float x = e.x + (narrow ? pad : roundf(e.w * .3f)), w = e.x + e.w - pad - x;
    y = MAX(y, st.y + sh) + (narrow ? 24 : 28);
    switch (su.stage) {
    case ST_ADDRESS: y = stage_address(x, y, w); break;
    case ST_SECRET: y = stage_secret(x, y, w); break;
    case ST_WORK: y = stage_work(x, y, w); break;
    case ST_PAGE: y = stage_page(x, y, w); break;
    case ST_ASK: y = stage_ask(x, y, w); break;
    case ST_DONE: y = stage_done(x, y, w); break;
    }
    return y + pad - e.y;
}
static float side_link(const char *key, const char *label, float x, float y, bool right, bool *hit) {
    UI *ui = app.ui;
    float w = ui_button_width(ui, IC_NONE, label, BTN_QUIET);
    *hit = ui_button(ui, ID("%s", key), rect(right ? x - w : x, y, w, 32), IC_NONE, label, BTN_QUIET);
    return w;
}
static const char *other_way(void) { return su.by_hand ? tr("Find the server by itself") : tr("Set up by hand"); }
static bool links_below(float w) { // the two do not fit beside each other
    UI *ui = app.ui;
    return !su.dialog && ui_button_width(ui, IC_NONE, tr("Look around first"), BTN_QUIET) + ui_button_width(ui, IC_NONE, other_way(), BTN_QUIET) > w + 24;
}
static void ways_out(Rect e, float y) { // quiet ones, under the envelope
    if (su.stage != ST_ADDRESS && su.stage != ST_SECRET) return;
    bool around = false, hand = false;
    if (!su.dialog) side_link("setup-demo", tr("Look around first"), e.x - 12, y, false, &around);
    bool inside = su.stage == ST_ADDRESS && su.said[0] && !looking(); // it stands beside the error then
    if (!inside) {
        if (links_below(e.w)) y += 34;
        side_link("setup-other-way", other_way(), e.x + e.w + 12, y, true, &hand);
    }
    if (around) look_around();
    if (hand) {
        probe_drop();
        su.by_hand = !su.by_hand;
        su.said[0] = su.looked[0] = 0;
        if (!su.by_hand) { go(ST_ADDRESS); if (addr_valid(text(&su.email))) look(); }
        else if (su.stage == ST_ADDRESS && addr_valid(text(&su.email))) go(ST_SECRET);
    }
}
bool setup_covers(void) { return app.setup_open && !su.dialog; }
void view_setup(void) {
    UI *ui = app.ui;
    static bool was_open;
    if (!app.setup_open) { was_open = false; return; }
    if (!was_open) {
        was_open = true;
        keeping(); // asks a thread: known long before the page that says it
        if (!su.dialog) fresh(false);
        su.height = 0;
    }
    if (left_over.n) sweep();
    if (looking()) {
        ui_repaint_in(ui, .1);
        if (su.probe->done) probe_finish();
    }
    if (su.dialog) {
        Rect b;
        bool room = ui->w >= 700; // beside the buttons, or under them
        float h = MAX(su.height, 200) + (room ? 0 : 36);
        if (!ui_modal_begin(ui, ID("setup"), &app.setup_open, 760, h, &b)) { if (!app.setup_open) leave(), su.dialog = false; return; }
        Scroll s = ui_scroll_begin(ui, ID("setup-scroll"), b, h);
        Rect e = rect(b.x, b.y - *s.offset, b.w, su.height);
        float need = envelope(e);
        if (app.setup_open) ways_out(inset(e, room ? 40 : 24, 0), e.y + su.height - (room ? 40 + 34 : 12));
        ui_scroll_end(ui, &s);
        ui_modal_end(ui);
        if (!app.setup_open) leave();
        if (fabsf(need - su.height) > .5f) { su.height = need; ui_repaint(ui); }
        if (!app.setup_open) su.dialog = false;
        return;
    }
    dl_rect(ui->d, rect(0, 0, ui->w, ui->h), ui->t->ink, 0);
    float w = MIN(800, ui->w - 32), h = su.height ? ui_anim(ui, ID("envelope-height"), su.height, .18f) : 420;
    float total = MAX(h, su.height) + 60 + (links_below(w) ? 34 : 0), y = MAX(16, MIN(roundf(ui->h * .15f), roundf((ui->h - total) / 2))); // the stamp stays where it is while the envelope grows
    Scroll s = ui_scroll_begin(ui, ID("setup-scroll"), rect(0, 0, ui->w, ui->h), total + 2 * 16);
    Rect e = rect(roundf((ui->w - w) / 2), y - *s.offset, w, h);
    dl_shadow(ui->d, e, 10, 40, 12, ui->t->shadow);
    dl_rect(ui->d, e, ui->t->sheet, 10);
    ui_push_clip(ui, e, 10);
    float need = envelope(e);
    ui_pop_clip(ui);
    if (app.setup_open) ways_out(e, e.y + e.h + 12);
    ui_scroll_end(ui, &s);
    if (fabsf(need - su.height) > .5f) { su.height = need; ui_repaint(ui); }
}
