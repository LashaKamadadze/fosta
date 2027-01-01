// uses: base/base.c base/loop.c crypto/hash.c crypto/aead.c crypto/base64.c draw/*.c font/*.c wl/*.c ui/*.c sys/*.c
// The toolkit as a screen reader meets it: a real window's widgets, through the
// real bridge, read and operated by libatspi (what Orca uses) on a private bus.
// Needs SYS_PYTHON and SYS_ATSPI: tests/sys_env.sh make T=a11y_ui test-one
#define main tree_main // its private bus, its client and its way of asking are what we need, its own test is not
#include "test_a11y.c"
#undef main
#include "ui/edit.h"

#define HASNT(got, want) do { const char *g_ = got; if (strstr(g_, want)) bad++, printf("line %d: %s\n         has %s\n", __LINE__, g_, want); } while (0)
const char *tr(const char *english) { return english; } // the application is not here
static UI *ui;
static int pressed;
static Buf name;
static float volume = .5f, side = 200;
static bool threads;
static Editor *letter;

static bool asking, card, arrows; // a question, a card with nothing to press, and a view whose arrows work without the keyboard's focus
static const char *says;
static float beside = 100;
static Id row;
static void more_view(void) {
    Rect b;
    if (says) ui_access(ui, ID("says"), rect(10, 200, 100, 20), "status", says, NULL);
    if (arrows) for (int i = 0; i < 2; i++) ui_access(ui, ID("row%d", i), rect(10, 220 + 20 * (float)i, 100, 20), "listitem", i ? "Second" : "First", NULL);
    ui_access_active(ui, 0, arrows ? row = ID("row1") : 0);
    if (arrows) beside = ui_splitter_right(ui, ID("right"), rect(596, 0, 2, ui->h), beside, 50, 200, 100), ui_access(ui, ID("right"), rect(596, 0, 2, ui->h), "splitter", "Width of the day", NULL);
    if (ui_modal_begin(ui, ID("ask"), &asking, 300, 200, &b)) {
        ui_access(ui, ID("title"), rect(b.x, b.y, 200, 20), "heading", "Is this right?", NULL);
        ui_access(ui, ID("text"), rect(b.x, b.y + 30, 200, 20), "label", "Look at it first.", NULL);
        ui_modal_end(ui);
    }
    if (card && ui_popup_begin(ui, ID("card"), 200, 100, &b)) {
        ui_access(ui, ID("name"), rect(b.x, b.y, 200, 20), "heading", "Lunch", NULL);
        ui_access(ui, ID("when"), rect(b.x, b.y + 30, 200, 20), "label", "13:00 to 14:00", NULL);
        ui_popup_end(ui);
    }
}
static void view(void) {
    if (ui_button(ui, ID("b"), rect(10, 10, 80, 32), IC_NONE, "Archive", 0)) {
        pressed++;
        ui_toast(ui, "Archived one", NULL, NULL, NULL);
    }
    ui_field(ui, ID("f"), rect(10, 50, 180, 32), &name, (FieldOpt){.placeholder = "Your name"});
    Rect r = rect(10, 90, 116, 24);
    ui_slider(ui, ID("v"), r, &volume, 0, 1);
    ui_access(ui, ID("v"), r, "slider", "Volume", NULL);
    r = rect(10, 120, 40, 32);
    ui_toggle(ui, ID("t"), r, &threads);
    ui_access(ui, ID("t"), r, "switch", "Threads", NULL);
    r = rect(side, 0, 2, ui->h);
    side = ui_splitter(ui, ID("s"), r, side, 160, 300);
    ui_access(ui, ID("s"), r, "splitter", "Width of the list", NULL);
    editor_view(ui, ID("l"), letter, rect(310, 10, 280, 200), (EditOpt){.placeholder = "Letter"}, NULL);
    more_view();
}
static int frames;
static void on_event(Window *w, const Event *e, void *user) {
    (void)user;
    if (e->type != EV_FRAME) { ui_event(ui, e); return; }
    frames++;
    ui_begin(ui);
    view();
    ui_end(ui);
    win_present(w, ui->d);
}
static Window *win;
static void turn(void) { // what was asked for is done in the next frame, and what comes of it drawn, and told, in the one after that
    for (int i = 0; i < 20; i++) loop_step(0.02);
    for (int i = 0, was; i < 2; i++) { was = frames; win_redraw(win); OK(COMES(frames > was)); }
}

int main(void) {
    const char *python = getenv("SYS_PYTHON"), *atspi = getenv("SYS_ATSPI");
    char script[PATH_MAX + 20], dir[PATH_MAX], launcher[600];
    if (!python || !*python || !atspi || !*atspi || access(python, X_OK) || !in_path("dbus-daemon")) {
        printf("skipped: needs SYS_PYTHON and SYS_ATSPI, see tests/sys_env.sh\n");
        return 0;
    }
    if (!realpath(__FILE__, dir)) die("run it from the project's directory");
    snprintf(script, sizeof script, "%.*s/a11y_client.py", (int)(strrchr(dir, '/') - dir), dir);
    new_home();
    setenv("GSETTINGS_BACKEND", "memory", 1);
    setenv("ATSPI_DBUS_IMPLEMENTATION", "dbus-daemon", 1); // not through the user's systemd
    setenv("LANG", "C.UTF-8", 1);
    loop_init();
    pid_t bus = start_bus(NULL);
    OK(bus_start());
    snprintf(launcher, sizeof launcher, "%s/libexec/at-spi-bus-launcher", atspi);
    char *const run[] = {launcher, "--launch-immediately", NULL};
    pid_t l = start(run, in_tmp("atspi.log"));
    if (!plat_init(true)) return 1;
    font_init();
    buf_str(&name, "Nino");
    letter = editor_new(true);
    editor_set_html(letter, "<div>Dear Ana</div><ul><li>გამარჯობა</li></ul>", -1);
    Window *w = win = win_open("Fosta", 600, 300, 100, 100, on_event, NULL);
    ui = ui_new(w);
    headless_set_size(w, 600, 300, 1);
    win_redraw(w);
    OK(COMES(bus_owner(bus_session(), "org.a11y.Bus"))); // ui_new has begun to look for it
    turn();
    switch_on();
    UNTIL(a11y_active());
    turn();
    pid_t p = client(python, script);
    IS(read_line(), "ready");

    IS(ask("tree()"), "['application', 'Fosta', [['frame', 'Fosta', [['button', 'Archive', []], ['entry', 'Your name', []], ['slider', 'Volume', []], "
        "['switch', 'Threads', []], ['split pane', 'Width of the list', []], ['entry', 'Letter', []]]]]]");
    IS(ask("find('Archive').do_action(0)"), "True");
    turn();
    OK(pressed == 1);
    HAS(ask("happened()"), "Archived one"); // the toast is spoken
    IS(ask("find('Your name').grab_focus()"), "True");
    turn();
    HAS(ask("states('Your name')"), "'focused'");
    ask("find('Your name').set_caret_offset(2)");
    turn();
    IS(ask("(find('Your name').get_caret_offset(), Atspi.Text.get_text(find('Your name'), 0, -1))"), "(2, 'Nino')");
    ask("Atspi.Value.set_current_value(find('Volume'), 0.75)");
    turn();
    OK(volume > .74f && volume < .76f);
    ask("find('Threads').do_action(0)");
    turn();
    OK(threads);
    HAS(ask("states('Threads')"), "checked");
    ask("Atspi.Value.set_current_value(find('Width of the list'), 220)");
    turn();
    OK(side == 220);
    // The letter: all of its text, the cursor in characters, a selection, the way out
    IS(ask("Atspi.Text.get_text(find('Letter'), 0, -1)"), "Dear Ana\\nგამარჯობა");
    HAS(ask("find('Letter').get_description()"), "Escape, then Tab");
    ask("find('Letter').grab_focus()");
    ask("find('Letter').set_caret_offset(12)");
    turn();
    IS(ask("find('Letter').get_caret_offset()"), "12");
    headless_event(w, &(Event){.type = EV_TEXT, .text = "ო"});
    turn();
    IS(ask("(Atspi.Text.get_text(find('Letter'), 9, 14), find('Letter').get_caret_offset())"), "('გამოა', 13)");

    // What nobody has the keyboard on is told all the same: a sentence that changes, once it rests
    ask("happened()");
    says = "Friday 1 January";
    turn();
    HASNT(ask("happened()"), "Friday 1 January");
    says = "Friday 1 January, 21:00";
    for (int i = 0; i < 50; i++) loop_step(0.02);
    win_redraw(win), turn();
    HAS(ask("happened()"), "Friday 1 January, 21:00");
    turn(), turn();
    HASNT(ask("happened()"), "Friday 1 January"); // once
    // a view whose arrows work without the focus says where they are
    ui_focus(ui, 0);
    arrows = true;
    turn();
    HAS(ask("states('Second')"), "'focused'");
    // the line at the left of a column: its number is the width of the column, and larger is wider
    IS(ask("[f(find('Width of the day')) for f in (Atspi.Value.get_minimum_value, Atspi.Value.get_maximum_value, Atspi.Value.get_current_value)]"), "[50.0, 200.0, 100.0]");
    ask("Atspi.Value.set_current_value(find('Width of the day'), 150)");
    turn();
    OK(beside == 150);
    // a card is read out, once, and the keyboard stays where it was
    ask("happened()");
    card = true;
    ui_popup_open(ui, ui_id(ui, "card"), rect(10, 10, 20, 20));
    turn();
    HAS(ask("happened()"), "Lunch. 13:00 to 14:00");
    turn();
    HASNT(ask("happened()"), "Lunch. 13:00");
    HAS(ask("states('Second')"), "'focused'");
    card = false;
    turn();
    // a question has its title for a name, and is what the reader goes to when nothing in it has the keyboard
    asking = true;
    turn();
    HAS(ask("states('Is this right?')"), "'focused'");
    IS(ask("find('Is this right?').get_child_at_index(1).get_name()"), "Look at it first.");
    // what changes under it is not said through it, but afterwards
    ask("happened()");
    says = "Saturday 2 January";
    turn();
    for (int i = 0; i < 50; i++) loop_step(0.02);
    win_redraw(win), turn();
    HASNT(ask("happened()"), "Saturday");
    asking = false;
    turn();
    for (int i = 0; i < 50; i++) loop_step(0.02);
    win_redraw(win), turn();
    HAS(ask("happened()"), "Saturday 2 January");

    if (bad) {
        Buf b = {0};
        read_file(in_tmp("atspi.log"), &b);
        read_file(in_tmp("client.log"), &b);
        printf("%s\n", b.p ? b.p : "");
        buf_free(&b);
    }
    ui_free(ui);
    win_close(w);
    editor_free(letter);
    buf_free(&name);
    sys_stop();
    plat_shutdown();
    render_shutdown();
    close(in);
    close(out);
    stop(&p);
    stop(&l);
    stop(&bus);
    end_home();
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
