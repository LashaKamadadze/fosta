// uses: base/base.c base/loop.c crypto/hash.c crypto/aead.c draw/image.c draw/inflate.c sys/wire.c sys/conn.c sys/bus.c sys/notify.c sys/tray.c sys/dh.c sys/tpm.c sys/secret.c sys/uri.c sys/nodump.c sys/portal.c sys/instance.c sys/events.c sys/keyring.c sys/a11y.c sys/self.c sys/box.c sys/box_lock.c
// The accessibility tree, read by libatspi (what Orca uses) on a private bus.
// Needs SYS_PYTHON and SYS_ATSPI: tests/sys_env.sh make T=a11y test-one
#include "sys_help.h"
#include "sys/a11y.h"
#include "sys/sys.h"
#include <limits.h>
#include <poll.h>

static int in = -1, out = -1, woken;
static char did[200];

static const char *read_line(void) { // while the loop turns, as the client asks us things
    static Buf lines[4];
    static int at;
    Buf *b = &lines[at++ & 3];
    buf_free(b);
    buf_str(b, "");
    for (double end = now_s() + STEADY; now_s() < end;) {
        struct pollfd p = {.fd = out, .events = POLLIN};
        while (poll(&p, 1, 0) > 0) {
            char c;
            if (read(out, &c, 1) != 1) return b->p;
            if (c == '\n') return b->p;
            buf_ch(b, c);
        }
        loop_step(0.01);
    }
    return "no answer";
}
static const char *ask(const char *what) {
    if (write(in, what, strlen(what)) < 0 || write(in, "\n", 1) < 0) return "gone";
    return read_line();
}
static void expect(int line, const char *got, const char *want) {
    if (!strcmp(got, want)) return;
    bad++;
    printf("line %d: got  %s\n         want %s\n", line, got, want);
}
#define IS(got, want) expect(__LINE__, got, want)
#define HAS(got, want) do { const char *g_ = got; if (!strstr(g_, want)) bad++, printf("line %d: %s\n         lacks %s\n", __LINE__, g_, want); } while (0)

static void switch_on(void) { // as a screen reader does when it starts
    Msg *m = msg_call("org.a11y.Bus", "/org/a11y/bus", "org.freedesktop.DBus.Properties", "Set");
    msg_put(m, "ssv", "org.a11y.Status", "IsEnabled", "b", 1);
    bus_send(bus_session(), m);
}
static void on_wake(void *user) { (void)user; woken++; }
static void on_act(void *win, u64 id, A11yDo what, double number, int from, int to, void *user) {
    (void)user;
    snprintf(did, sizeof did, "%d %llu %d %g %d %d", *(int *)win, (unsigned long long)id, what, number, from, to);
}
static pid_t client(const char *python, const char *script) {
    int a[2], b[2];
    if (pipe2(a, O_CLOEXEC) || pipe2(b, O_CLOEXEC)) die("pipe");
    fflush(stdout);
    pid_t p = fork();
    if (!p) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        dup2(a[0], 0);
        dup2(b[1], 1);
        int log = open(in_tmp("client.log"), O_WRONLY | O_CREAT | O_APPEND, 0600);
        dup2(log, 2);
        execl(python, python, script, (char *)NULL);
        _exit(127);
    }
    close(a[0]);
    close(b[1]);
    in = a[1];
    out = b[0];
    return p;
}

static void test_tree(void) {
    int one = 1;
    char body[64] = "გამარჯობა, Nino. How are you?\nSecond line";
    A11yNode n[] = {
        {.id = 1, .r = {0, 0, 200, 600}, .role = "tool bar", .name = "Actions"},
        {.id = 2, .r = {10, 10, 80, 32}, .role = "button", .name = "Archive", .hint = "Move it out of the inbox", .parent = 1},
        {.id = 3, .r = {10.4f, 50.6f, 80, 32}, .role = "checkbox", .name = "Calendar", .value = "on", .parent = 1},
        {.id = 4, .r = {200, 0, 300, 40}, .role = "heading", .name = "Inbox", .level = 1},
        {.id = 5, .r = {200, 40, 300, 64}, .role = "listitem", .name = "Nino, Hello", .value = "unread"},
        {.id = 6, .r = {200, 104, 300, 64}, .role = "listitem", .name = "Ana, Lunch", .value = "selected"},
        {.id = 7, .r = {500, 100, 400, 300}, .role = "text", .name = "Message", .value = body, .flags = A11Y_MULTILINE | A11Y_CARET, .caret = 3, .from = 3, .to = 3},
        {.id = 8, .r = {500, 0, 400, 30}, .role = "password", .name = "Password", .value = "geheim"},
        {.id = 0xFFFFFFFFFFFFFFFF, .r = {500, 40, 400, 30}, .role = "slider", .name = "Text size", .number = 1.5, .lo = 1, .hi = 2},
        {.id = 9, .r = {900, 40, 10, 30}, .role = "progress", .name = "Storage", .value = "3 of 10 GB", .flags = A11Y_DISABLED},
        {.id = 9, .role = "button", .name = "The same id again"},
        {.id = 10, .r = {0, 5000, 10, 10}, .role = "no such role", .name = "Far"},
    };
    a11y_frame(&one, "Fosta: Inbox", 1000, 700, true, n, COUNT(n), 2);
    IS(ask("tree()"), "['application', 'Fosta', [['frame', 'Fosta: Inbox', [['tool bar', 'Actions', [['button', 'Archive', []], ['check box', 'Calendar', []]]], "
        "['heading', 'Inbox', []], ['list item', 'Nino, Hello', []], ['list item', 'Ana, Lunch', []], ['entry', 'Message', []], ['password text', 'Password', []], "
        "['slider', 'Text size', []], ['progress bar', 'Storage', []], ['panel', 'Far', []]]]]]");
    IS(ask("[o.value_nick for o in (find('Archive').get_role(), find('Message').get_role(), find('Fosta: Inbox').get_role(), app().get_role())]"), "['button', 'entry', 'frame', 'application']");
    IS(ask("states('Archive')"), "['enabled', 'focusable', 'focused', 'sensitive', 'showing', 'visible']");
    IS(ask("states('Calendar')"), "['checkable', 'checked', 'enabled', 'focusable', 'sensitive', 'showing', 'visible']");
    IS(ask("states('Ana, Lunch')"), "['enabled', 'focusable', 'selectable', 'selected', 'sensitive', 'showing', 'visible']");
    IS(ask("states('Nino, Hello')"), "['enabled', 'focusable', 'sensitive', 'showing', 'visible']"); // a reader says "not selected" of whatever could be: here nothing is chosen from
    IS(ask("states('Message')"), "['editable', 'enabled', 'focusable', 'multi-line', 'selectable-text', 'sensitive', 'showing', 'visible']");
    IS(ask("states('Storage')"), "['showing', 'visible']");
    IS(ask("states('Far')"), "['enabled', 'sensitive', 'visible']");
    IS(ask("states('Fosta: Inbox')"), "['active', 'enabled', 'sensitive', 'showing', 'visible']");
    IS(ask("(find('Archive').get_description(), find('Nino, Hello').get_description(), find('Ana, Lunch').get_description(), find('Storage').get_description())"),
       "('Move it out of the inbox', 'unread', '', '3 of 10 GB')");
    IS(ask("(box('Calendar'), box('Calendar', Atspi.CoordType.PARENT), box('Message'), box('Fosta: Inbox'))"), "((10, 51, 80, 32), (10, 51, 80, 32), (500, 100, 400, 300), (0, 0, 1000, 700))");
    IS(ask("find('Fosta: Inbox').get_accessible_at_point(20, 20, Atspi.CoordType.WINDOW).get_name()"), "Archive");
    IS(ask("(find('Calendar').get_parent().get_name(), find('Calendar').get_index_in_parent(), find('Message').get_index_in_parent(), find('Actions').get_parent().get_name())"),
       "('Actions', 1, 4, 'Fosta: Inbox')");
    IS(ask("find('Inbox').get_attributes()['level']"), "1");
    IS(ask("(app().get_toolkit_name(), app().get_atspi_version() if hasattr(app(), 'get_atspi_version') else '2.1')"), "('fosta', '2.1')");

    // Doing things
    IS(ask("(find('Archive').get_n_actions(), find('Archive').get_action_name(0), find('Archive').do_action(0))"), "(1, 'click', True)");
    IS(did, "1 2 0 0 0 0");
    IS(ask("find('Calendar').get_action_name(0)"), "toggle");
    IS(ask("find('Message').grab_focus()"), "True");
    IS(did, "1 7 1 0 0 0");
    ask("find('Ana, Lunch').scroll_to(Atspi.ScrollType.ANYWHERE)");
    IS(did, "1 6 2 0 0 0");
    IS(ask("[f(find('Text size')) for f in (Atspi.Value.get_minimum_value, Atspi.Value.get_maximum_value, Atspi.Value.get_current_value)]"), "[1.0, 2.0, 1.5]");
    ask("Atspi.Value.set_current_value(find('Text size'), 7)");
    IS(did, "1 18446744073709551615 3 2 0 0");

    // Text, in characters there and in bytes here
    IS(ask("[(Atspi.Text.get_character_count(t), Atspi.Text.get_caret_offset(t), Atspi.Text.get_text(t, 0, 9), Atspi.Text.get_text(t, 28, -1)) for t in [find('Message')]]"),
       "[(41, 1, 'გამარჯობა', '?\\nSecond line')]");
    static const char *const unit[] = {"CHAR", "WORD", "SENTENCE", "LINE"};
    static const char *const want[] = {"('N', 11, 12)", "('Nino. ', 11, 17)", "('How are you?\\n', 17, 30)", "('Second line', 30, 41)"};
    static const int at[] = {11, 13, 20, 41};
    for (int i = 0; i < 4; i++) {
        char q[300];
        snprintf(q, sizeof q, "[(r.content, r.start_offset, r.end_offset) for r in [Atspi.Text.get_string_at_offset(find('Message'), %d, Atspi.TextGranularity.%s)]][0]", at[i], unit[i]);
        IS(ask(q), want[i]);
    }
    IS(ask("chr(Atspi.Text.get_character_at_offset(find('Message'), 2))"), "მ");
    ask("Atspi.Text.set_caret_offset(find('Message'), 10)");
    IS(did, "1 7 4 0 28 28");
    ask("Atspi.Text.add_selection(find('Message'), 11, 15)");
    IS(did, "1 7 4 0 29 33");
    IS(ask("Atspi.Text.get_text(find('Password'), 0, -1)"), "••••••");
    ask("Atspi.Text.set_caret_offset(find('Password'), 2)");
    IS(did, "1 8 4 0 2 2");
    IS(ask("Atspi.Text.get_text(find('Inbox'), 0, -1)"), "Inbox");

    // What changes is told, and nothing else
    ask("happened()");
    a11y_frame(&one, "Fosta: Inbox", 1000, 700, true, n, COUNT(n), 2);
    IS(ask("happened()"), "[]");
    a11y_frame(&one, "Fosta: Inbox", 1000, 700, true, n, COUNT(n), 7);
    IS(ask("happened()"), "[('object:state-changed:focused', 'Archive', 0, 0, 0), ('object:state-changed:focused', 'Message', 1, 0, 0)]");
    strcpy(body, "გამა ჯობა, Nino. How are you?\nSecond line");
    n[6].caret = n[6].from = n[6].to = 13;
    a11y_frame(&one, "Fosta: Inbox", 1000, 700, true, n, COUNT(n), 7);
    HAS(ask("happened()"), "('object:text-changed:delete', 'Message', 4, 1, 'რ'), ('object:text-changed:insert', 'Message', 4, 1, ' '), ('object:text-caret-moved', 'Message', 5, 0, 0)");
    n[6].from = 0;
    a11y_frame(&one, "Fosta: Inbox", 1000, 700, true, n, COUNT(n), 7);
    IS(ask("happened()"), "[('object:text-selection-changed', 'Message', 0, 0, 0)]");
    IS(ask("[(r.start_offset, r.end_offset) for r in [Atspi.Text.get_selection(find('Message'), 0)]]"), "[(0, 5)]");
    n[2].value = "off";
    n[4].name = "Nino, Hello again";
    n[8].number = 2;
    a11y_frame(&one, "Fosta: Inbox", 1000, 700, true, n, COUNT(n), 7);
    IS(ask("happened()"), "[('object:state-changed:checked', 'Calendar', 0, 0, 0), ('object:property-change:accessible-name', 'Nino, Hello again', 0, 0, 'Nino, Hello again'), "
        "('object:property-change:accessible-value', 'Text size', 0, 0, 0)]");
    // One goes, one comes, two change places
    A11yNode m[COUNT(n)];
    memcpy(m, n, sizeof n);
    m[4] = n[5];
    m[5] = n[4];
    m[3] = (A11yNode){.id = 77, .r = {200, 0, 300, 40}, .role = "button", .name = "New"};
    a11y_frame(&one, "Fosta: Sent", 1000, 700, false, m, COUNT(m), 7);
    const char *h = ask("[(e[0], e[1], e[2]) for e in happened()]");
    HAS(h, "('object:children-changed:remove', 'Fosta: Sent', 1)");
    HAS(h, "('object:children-changed:add', 'Fosta: Sent', 1)");
    HAS(h, "('window:deactivate', 'Fosta: Sent', 0)");
    HAS(ask("tree()"), "['frame', 'Fosta: Sent', [['tool bar', 'Actions', [['button', 'Archive', []], ['check box', 'Calendar', []]]], ['button', 'New', []], "
        "['list item', 'Ana, Lunch', []], ['list item', 'Nino, Hello again', []], ['entry', 'Message', []]");
    // Many frames in a row are told as one
    for (int i = 0; i < 50; i++) {
        n[4].name = i % 2 ? "Odd" : "Even";
        a11y_frame(&one, "Fosta: Sent", 1000, 700, false, m, COUNT(m), 7);
        m[5].name = n[4].name;
    }
    h = ask("len(happened())");
    OK(atoi(h) >= 1 && atoi(h) <= 3);
    a11y_say("Archived", false);
    HAS(ask("happened()"), "('object:announcement', 'Fosta: Sent', 1, 0, 'Archived')");

    // A second window; and one closed while the reader still holds it
    int two = 2;
    a11y_frame(&two, "Write", 500, 500, true, n, 2, 0);
    IS(ask("[app().get_child_at_index(i).get_name() for i in range(app().get_child_count())]"), "['Fosta: Sent', 'Write']");
    ask("globals().__setitem__('held', find('Write'))");
    a11y_gone(&two);
    a11y_gone(&two);
    HAS(ask("happened()"), "'window:destroy'");
    IS(ask("[app().get_child_at_index(i).get_name() for i in range(app().get_child_count())]"), "['Fosta: Sent']");
    ask("held.get_child_count()");
    ask("held.get_child_at_index(0)");
    IS(ask("find('Fosta: Sent').get_child_at_index(99)"), "None");
}

int main(void) {
    const char *python = getenv("SYS_PYTHON"), *atspi = getenv("SYS_ATSPI");
    char script[PATH_MAX + 20], dir[PATH_MAX], launcher[600];
    if (!python || !atspi || !in_path("dbus-daemon")) { printf("skipped: needs SYS_PYTHON and SYS_ATSPI, see tests/sys_env.sh\n"); return 0; }
    if (!realpath(__FILE__, dir)) die("run it from the project's directory");
    snprintf(script, sizeof script, "%.*s/a11y_client.py", (int)(strrchr(dir, '/') - dir), dir);
    new_home();
    setenv("GSETTINGS_BACKEND", "memory", 1);
    setenv("ATSPI_DBUS_IMPLEMENTATION", "dbus-daemon", 1); // not through the user's systemd
    setenv("LANG", "C.UTF-8", 1);
    loop_init();
    pid_t bus = start_bus(NULL);
    OK(bus_start());
    a11y_start(on_wake, on_act, NULL);
    for (int i = 0; i < 20; i++) loop_step(0.02);
    OK(!a11y_active()); // nobody there: nothing started
    a11y_frame(&bad, "x", 1, 1, true, NULL, 0, 0);
    a11y_say("x", true);
    snprintf(launcher, sizeof launcher, "%s/libexec/at-spi-bus-launcher", atspi);
    char *const run[] = {launcher, "--launch-immediately", NULL};
    pid_t l = start(run, in_tmp("atspi.log"));
    UNTIL(bus_owner(bus_session(), "org.a11y.Bus"));
    for (int i = 0; i < 20; i++) loop_step(0.02);
    OK(!a11y_active()); // running, but not for anybody
    switch_on();
    UNTIL(a11y_active());
    OK(woken == 1);
    pid_t p = client(python, script);
    IS(read_line(), "ready");
    if (a11y_active()) test_tree();
    // The accessibility bus goes away and comes back
    stop(&l);
    UNTIL(!a11y_active() && !bus_owner(bus_session(), "org.a11y.Bus"));
    l = start(run, in_tmp("atspi.log"));
    UNTIL(bus_owner(bus_session(), "org.a11y.Bus"));
    switch_on();
    UNTIL(a11y_active());
    a11y_frame(&bad, "Back", 1, 1, true, NULL, 0, 0);
    for (int i = 0; i < 5; i++) loop_step(0.02);
    if (bad) {
        Buf b = {0};
        read_file(in_tmp("atspi.log"), &b);
        read_file(in_tmp("client.log"), &b);
        printf("%s\n", b.p ? b.p : "");
        buf_free(&b);
    }
    sys_stop();
    OK(!a11y_active());
    close(in);
    close(out);
    stop(&p);
    stop(&l);
    stop(&bus);
    end_home();
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
