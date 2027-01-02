// uses: base/*.c mail/*.c net/*.c crypto/*.c draw/image*.c sys/box.c sys/box_image.c sys/box_lock.c draw/inflate.c pim/*.c sys/secret.c sys/conn.c sys/wire.c sys/dh.c sys/tpm.c app/settings.c app/tr.c app/tr_ka.c
// An event with a changed and a deleted day, and a contact, move between two accounts, and the program is killed at any
// moment of it: every time there is one of each in the end, whole, and nobody else's is touched. Then things that are made
// and changed at once: a mailbox and the letter moved into it, an event, a contact, a draft. run.sh killed
#define main twins_main
#include "twins.c"
#undef main
#include <signal.h>
#include <sys/wait.h>

static int contact_in(int account, const char *name) { for (int i = 0; i < contact_count(); i++) if (contact_at(i)->account == account && str_eq(contact_at(i)->name, name)) return contact_at(i)->id; return 0; }
static void begin(void) {
    loop_init();
    mail_files_begin(); // as main.c: what a slow disk had not taken when the last run was killed lies in memory, and comes from there
    mail_init(false);
    for (int i = 0; i < account_count(); i++) { if (str_starts(account_at(i)->email, "ana@")) ana = account_at(i)->id; else beka = account_at(i)->id; }
}
static int child(void (*fn)(int), int arg) { // in a process of its own; its exit code, or -1 when it was killed. What fell over was not
    fflush(stdout);
    pid_t p = fork();
    if (!p) { bad = 0; begin(); fn(arg); mail_files_end(5); fflush(stdout); _exit(bad ? 1 : 0); }
    int st;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : WTERMSIG(st) == SIGKILL ? -1 : 128 + WTERMSIG(st);
}
static void set_up(int x) {
    (void)x;
    ana = add("ana"); beka = add("beka");
    WAIT(calm() && calendar_of(ana) && calendar_of(beka), 30);
    for (int i = 0; i < 4; i++) { char t[20]; snprintf(t, sizeof t, "Of ana %d", i); new_event(ana, t); new_contact(ana, t); snprintf(t, sizeof t, "Of beka %d", i); new_event(beka, t); new_contact(beka, t); }
    WAIT(calm(), 30);
    let(1);
    mail_shutdown();
}
static void moves_and_dies(int ms) {
    WAIT((event_in(ana, "Mover") || event_in(beka, "Mover")) && (contact_in(ana, "Carried") || contact_in(beka, "Carried")), 10);
    if (ms % 2) WAIT(calm(), 15); // else while it is still connecting
    int e = event_in(ana, "Mover"), there = e ? beka : ana, c;
    move_event(e ? e : event_in(beka, "Mover"), there);
    Contact t = *contact_get((c = contact_in(ana, "Carried")) ? c : contact_in(beka, "Carried"));
    t.account = c ? beka : ana;
    contact_save(&t);
    let(ms / 1000.);
    kill(getpid(), SIGKILL);
}
static void settles(int x) {
    (void)x;
    WAIT(calm(), 40);
    let(.5);
    WAIT(calm(), 20);
    int of_it = 0;
    for (int i = 1; i < 500; i++) of_it += event_get(i) && str_eq(event_get(i)->uid, "mover-1");
    CHECK(of_it == 2);
    CHECK((!!event_in(ana, "Mover") + !!event_in(beka, "Mover") == 1 && !!contact_in(ana, "Carried") + !!contact_in(beka, "Carried") == 1) || (printf("    the event: %d with ana, %d with beka; the contact: %d, %d\n", !!event_in(ana, "Mover"), !!event_in(beka, "Mover"), !!contact_in(ana, "Carried"), !!contact_in(beka, "Carried")), false));
    mail_shutdown();
}
static bool same_object(const Json *a, const Json *b) { // the server gives the members in any order
    if (!a || !b || a->type != b->type || a->len != b->len) return false;
    if (a->type != J_OBJ && a->type != J_ARR) { Buf x = {0}, y = {0}; json_write(a, &x); json_write(b, &y); bool same = x.n == y.n && !memcmp(x.p, y.p, x.n); buf_free(&x); buf_free(&y); return same; }
    for (const Json *x = a->child, *y = b->child; x; x = x->next, y = a->type == J_ARR ? y->next : y) if (!same_object(x, a->type == J_OBJ ? json_get(b, x->key) : y)) return false;
    return true;
}
static bool all_there(const Json *was, const Json *now) { // but for the two that move
    for (const Json *x = was->child; x; x = x->next) {
        if (str_eq(json_str(x, "uid"), "mover-1") || str_eq(json_str(x, "uid"), "carried-1")) continue;
        const Json *y = now ? now->child : NULL;
        while (y && !str_eq(json_str(y, "id"), json_str(x, "id"))) y = y->next;
        if (!same_object(x, y)) {
            Buf p = {0}, q = {0};
            json_write(x, &p); if (y) json_write(y, &q);
            printf("  %s has changed\n    was %.700s\n    is  %.700s\n", json_str(x, "id"), p.p, q.p ? q.p : "gone");
            return false;
        }
    }
    return true;
}
static void one_of_each(const char *when, int ms) {
    int e = events("ana", "Mover") + events("beka", "Mover"), c = titled("ana", "ContactCard", "uid", "carried-1", NULL) + titled("beka", "ContactCard", "uid", "carried-1", NULL);
    const Json *it = NULL;
    titled("ana", "CalendarEvent", "title", "Mover", &it);
    if (!it) titled("beka", "CalendarEvent", "title", "Mover", &it);
    const Json *o = json_get(it, "recurrenceOverrides"), *changed = json_path(it, "recurrenceOverrides/2031-03-10T10:00:00");
    bool whole = o && o->len == 2 && str_eq(json_str(changed, "title"), "Mover, other room") && str_eq(json_str(it, "color"), "teal");
    if (e != 1 || c != 1 || !whole) { bad++; printf("  %s, killed after %d ms: %d events, %d contacts, the event is %s\n", when, ms, e, c, whole ? "whole" : "not whole"); Buf p = {0}; if (it) json_write(it, &p); printf("    %.900s\n", p.p ? p.p : ""); fflush(stdout); }
}
// ── What was just made is named by the next thing done to it ────
static int turn;
void outbox_flush(void); // model.h: a draft goes out at once, not only after a pause in the writing
static void name_of(const char *what, char out[40]) { snprintf(out, 40, "%s %d", what, turn); }
static void mark_of_turn(char out[25]) { snprintf(out, 25, "%024x", 0xabc000 + turn); }
static void letter_of_turn(Draft *d, int rev) { snprintf(d->letter, sizeof d->letter, "%016x", 0xabc000 + turn), d->rev = rev; } // the window keeps both with its copy, and has them again after a start
static void makes_and_dies(int ms) {
    char box[40], ev[40], ct[40], open[40], mark[25], more[60];
    name_of("Box", box); name_of("Fresh", ev); name_of("Friend", ct); name_of("Open", open); mark_of_turn(mark);
    WAIT(letter_in(ana, "weekly") && calendar_of(ana), 10);
    if (turn % 2) WAIT(calm(), 15);
    Draft d = {.account = ana, .subject = xstrdup(open), .html = xstrdup("<p>in the clear</p>"), .mark = xstrdup(mark)};
    letter_of_turn(&d, 1);
    draft_save(&d);
    outbox_flush();
    int letter = letter_in(ana, "weekly")->id;
    act_move(&letter, 1, box_create(ana, box, 0));
    int e = new_event(ana, ev), c = new_contact(ana, ct);
    char kal[40], me[40];
    name_of("Kalender", kal); name_of("Me", me);
    cal_save(&(Calendar){.account = ana, .name = kal, .color = 0xFF2C5F93, .visible = true});
    account_save_identity(ana, &(Identity){.name = me, .email = (char *)"ana@example.org"});
    if (turn % 3) let(ms / 2000.);
    CalEvent x = *event_get(e);
    snprintf(more, sizeof more, "%s, changed", ev);
    x.title = more;
    event_save(&x, 0, 0);
    Contact y = *contact_get(c);
    snprintf(more, sizeof more, "%s, changed", ct);
    y.name = more;
    contact_save(&y);
    free(d.html);
    d.html = xstrdup("<p>in the clear, and more</p>");
    d.rev = 2;
    draft_save(&d);
    outbox_flush();
    let(ms / 1000.);
    kill(getpid(), SIGKILL);
}
static int open_ones(void) { char open[40]; name_of("Open", open); return titled("ana", "Email", "subject", open, NULL); }
static void goes_on(int way) { // 0: as it is; 1: Encrypt at once; 2: a little later; 3: written on, and then Encrypt; 4: Encrypt, killed again, and Encrypt once more (5)
    const bool again = way == 5;
    char mark[25], open[40];
    mark_of_turn(mark); name_of("Open", open);
    Draft d = {.account = ana, .subject = xstrdup(open), .html = xstrdup("<p>in the clear, once more</p>"), .mark = xstrdup(mark)};
    letter_of_turn(&d, 2);
    if (way == 2) let(.7);
    if (way == 3) {
        WAIT(calm(), 20);
        draft_save(&d);
        outbox_flush();
        WAIT(calm(), 20);
        let(.3);
        int n = open_ones();
        CHECK(n == 1 || (printf("    %d of them\n", n), false));
    }
    if (way == 0) { WAIT(calm(), 40); CHECK(open_ones() == 1); }
    mail_letter_kept(d.letter, 2); // the window has its copy from before the kill
    if (again) CHECK(WAIT(mail_read(), 10) && draft_was_sealed(mark)); // the window opens no copy before mail_read. Else it would come back without Encrypt, and be saved in the open once more
    d.encrypt = true;
    d.rev = 3;
    int number = draft_take_back(&d);
    if (way == 4) { let(turn % 10 / 100.); if (turn % 2) mail_letter_kept(d.letter, 3), let(.03); kill(getpid(), SIGKILL); } // before the encrypted one is on the disk, and after it
    if (way == 3) { let(2); CHECK(draft_taken(number) == 0 && open_ones() == 1); } // what the server has may be all that there is of the last words, until the window has them on the disk
    mail_letter_kept(d.letter, 3); // as the window says it then (show_state, app/compose_keep.c)
    WAIT(draft_taken(number) == 1, 60);
    CHECK(open_ones() == 0);
    let(1);
    CHECK(open_ones() == 0);
    WAIT(calm(), 40);
    draft_free(&d);
    mail_shutdown();
}
static void made(int ms, int way) {
    char box[40], ev[40], ct[40], more[60];
    const Json *b = NULL, *l = NULL;
    name_of("Box", box); name_of("Fresh", ev); name_of("Friend", ct);
    bool there = titled("ana", "Mailbox", "name", box, &b) == 1 && titled("ana", "Email", "subject", "The weekly letter", &l) == 1;
    there = b && l && json_get(json_get(l, "mailboxIds"), json_str(b, "id")) && json_get(l, "mailboxIds")->len == 1;
    snprintf(more, sizeof more, "%s, changed", ev);
    int e = events("ana", more), old = events("ana", ev), c = 0, oldc = 0;
    snprintf(more, sizeof more, "%s, changed", ct);
    const Json *all = all_of("ana", "ContactCard");
    for (const Json *x = all ? all->child : NULL; x; x = x->next) { const char *n = json_str(json_get(x, "name"), "full"); c += str_eq(n, more); oldc += str_eq(n, ct); }
    int kals = 0, mes = 0;
    name_of("Kalender", box); name_of("Me", ev);
    all = all_of("ana", "Calendar");
    for (const Json *x = all ? all->child : NULL; x; x = x->next) kals += str_eq(json_str(x, "name"), box);
    all = json_get(ask("ana", "Identity/get", "\"ids\":null"), "list");
    for (const Json *x = all ? all->child : NULL; x; x = x->next) {
        if (!str_eq(json_str(x, "name"), ev)) continue;
        mes++;
        snprintf(more, sizeof more, "\"destroy\":[\"%s\"]", json_str(x, "id")); // it allows twenty
        ask("ana", "Identity/set", more);
    }
    if (kals != 1 || mes != 1) { bad++; printf("  turn %d, killed after %d ms: %d calendars, %d identities\n", turn, ms, kals, mes); fflush(stdout); }
    if (!there || e != 1 || old || c != 1 || oldc) { bad++; printf("  turn %d, killed after %d ms, way %d: the letter is %s in the new mailbox, events %d (unchanged %d), contacts %d (unchanged %d)\n", turn, ms, way, there ? "" : "not", e, old, c, oldc);
        Buf t = {0};
        if (!there) { json_write(l, &t); buf_str(&t, "\n    "); json_write(all_of("ana", "Mailbox"), &t); printf("    %s\n", t.p); }
        buf_free(&t);
        fflush(stdout);
    }
}
static void what_was_made(int rounds) {
    CHECK(system("tests/stalwart/deliver.sh ana@example.org tests/stalwart/mail/list.eml") == 0);
    for (turn = 1; turn <= rounds && bad < 6; turn++) {
        int ms = turn < 14 ? turn : turn * 17 % 400, way = turn % 5;
        CHECK(child(makes_and_dies, ms) == -1);
        if (way == 4) CHECK(child(goes_on, 4) == -1);
        if (child(goes_on, way == 4 ? 5 : way)) { bad++; printf("  turn %d, killed after %d ms, way %d: the open draft\n", turn, ms, way); fflush(stdout); }
        made(ms, way);
    }
}
#ifndef KILLED_ONLY_PARTS // sends.c has its own
int main(void) {
    char args[1200];
    if (child(set_up, 0)) return 1;
    snprintf(args, sizeof args, "\"create\":{\"x\":{\"@type\":\"Event\",\"calendarIds\":{\"%s\":true},\"uid\":\"mover-1\",\"title\":\"Mover\",\"start\":\"2031-03-03T10:00:00\",\"timeZone\":\"Asia/Tbilisi\",\"duration\":\"PT1H\","
             "\"color\":\"teal\",\"recurrenceRule\":{\"@type\":\"RecurrenceRule\",\"frequency\":\"weekly\",\"count\":5},\"recurrenceOverrides\":{\"2031-03-10T10:00:00\":{\"title\":\"Mover, other room\"},\"2031-03-17T10:00:00\":{\"excluded\":true}}}}",
             json_str(json_path(ask("ana", "Calendar/get", "\"ids\":null"), "list/0"), "id"));
    if (!json_path(ask("ana", "CalendarEvent/set", args), "created/x")) {
        const char *r = str_ifind(args, "\"recurrenceRule\":{");
        char more[1200];
        snprintf(more, sizeof more, "%.*s\"recurrenceRules\":[{\"@type\":\"RecurrenceRule\",\"frequency\":\"weekly\",\"count\":5}]%s", (int)(r - args), args, strstr(r, ",\"recurrenceOverrides\""));
        CHECK(json_path(ask("ana", "CalendarEvent/set", more), "created/x"));
    }
    snprintf(args, sizeof args, "\"create\":{\"c\":{\"@type\":\"Card\",\"version\":\"1.0\",\"uid\":\"carried-1\",\"kind\":\"individual\",\"addressBookIds\":{\"%s\":true},\"name\":{\"full\":\"Carried\"}}}", json_str(json_path(ask("ana", "AddressBook/get", "\"ids\":null"), "list/0"), "id"));
    CHECK(json_path(ask("ana", "ContactCard/set", args), "created/c"));
    CHECK(!child(settles, 0));
    const Json *was[4] = {all_of("ana", "CalendarEvent"), all_of("ana", "ContactCard"), all_of("beka", "CalendarEvent"), all_of("beka", "ContactCard")};
    int rounds = getenv("ROUNDS") ? atoi(getenv("ROUNDS")) : 40;
    for (int i = 0; i < rounds && bad < 6; i++) {
        const bool again = i % 2; // and once more before anything is settled, both in the first moments of a start: there, back, and the first order may be just on its way
        int ms = again ? i % 5 * 2 : i < 12 ? i : i * 7 % 200;
        CHECK(child(moves_and_dies, ms) == -1);
        if (again) { ms = 6 + i % 11 * 2; CHECK(child(moves_and_dies, ms) == -1); }
        if (child(settles, 0)) { bad++; printf("  round %d, killed after %d ms: here it does not settle\n", i, ms); }
        one_of_each("settled", ms);
    }
    for (int i = 0; i < 4; i++) CHECK(was[i] && was[i]->len >= 4 && all_there(was[i], all_of(i < 2 ? "ana" : "beka", i % 2 ? "ContactCard" : "CalendarEvent")));
    what_was_made(getenv("MADE") ? atoi(getenv("MADE")) : rounds);
    printf(bad ? "%d wrong\n" : "killed: good\n", bad);
    return bad != 0;
}
#endif
