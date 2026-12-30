// uses: app/[a-l]*.c app/[n-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// Several kinds of files at once, given to "Import from another program": each says what came of it, and what was left out.
#include "app/prefs.h"
#include "app/contacts.h"
#include "app/shell.h"
#include "steady.h"
#include <unistd.h>

static int bad;
#define CHECK(c) do { if (!(c)) bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #c); } while (0)
static void run(double seconds) { live(seconds); }
static bool says(const char *text) { return ui_access_find(app.ui, text, "alert", &(Rect){0}); }
static char dir[] = "/tmp/test-import-XXXXXX";
static char *file(const char *name, const char *text) {
    char path[200];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    CHECK(write_file(path, text, strlen(text), 0600));
    return xstrdup(path);
}
static void quiet(void) { // until the messages have gone
    double since = now_s(); // between two frames nothing is named for a moment
    COMES((says("Imported") ? (since = now_s()) : 0, now_s() - since > .5));
}

int main(void) {
    if (!mkdtemp(dir)) return 1;
    static const char *const vars[] = {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    app_run.headless = true;
    loop_init();
    settings_load();
    CHECK(plat_init(true));
    font_init();
    app_begin(true, 1, (char *[]){"fosta", NULL});
    run(.3);

    char *book = file("book.csv", "First Name,Last Name,Labels,E-mail Address\nGvantsa,Import,,g@import.example\nOto,Import,,o@import.example\n,,Climbers,\n");
    char *dates = file("dates.ics", "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:x\r\nBEGIN:VEVENT\r\nUID:one@import\r\nDTSTAMP:20261201T100000Z\r\nDTSTART:20261228T100000Z\r\n"
                             "DTEND:20261228T110000Z\r\nSUMMARY:Imported lunch\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
    char *old = file("Old import", "From a@x.example Sat Jan  4 10:00:00 2025\nFrom: A <a@x.example>\nSubject: One\nDate: Sat, 4 Jan 2025 10:00:00 +0400\n\nWords\n\n"
                                   "From a@x.example Sat Jan  4 11:00:00 2025\nFrom: A <a@x.example>\nSubject: Two\nDate: Sat, 4 Jan 2025 11:00:00 +0400\n\nWords\n");
    const char *left = "Imported 2 contacts. 1 line had no name, address or number.";
    bring_over((char *[]){book, dates, old}, 3);
    CHECK(files_reading() && forms_unsaved()); // a worker reads them, and the window goes on (499)
    CHECK(COMES(says(left)));
    CHECK(COMES(says("Imported 1 event")));
    CHECK(COMES(says("Imported 2 letters into Old import")));
    quiet();
    // Again: they are known. What an import before this one left out is not told again
    bring_over((char *[]){book}, 1);
    CHECK(COMES(says("There were no new contacts in this file. 1 line had no name, address or number.")) && !says("Imported"));
    bring_over((char *[]){dates}, 1);
    CHECK(COMES(says("Imported 1 event")) && !says("Imported 2"));

    // Two at once: one after the other, in their order. Behind the lock nothing is brought in, only afterwards
    quiet();
    char *more = file("more.csv", "Name,Email\nNana,nana@import.example\n"), *again = file("again.csv", "Name,Email\nNana,nana@import.example\nLela,lela@import.example\n");
    CHECK(lock_set("correct horse")); // without one the lock opens by itself
    app.locked = true;
    bring_over((char *[]){more}, 1);
    bring_over((char *[]){again}, 1);
    run(1.5);
    CHECK(files_reading() && !contact_by_email("nana@import.example"));
    app.locked = false;
    CHECK(lock_set(NULL));
    CHECK(COMES(says("Imported 1 contact, 1 was there already")));
    CHECK(!files_reading() && contact_by_email("nana@import.example") && contact_by_email("lela@import.example"));
    // Letters are not made to wait behind them
    quiet();
    bring_over((char *[]){more}, 1);
    bring_over((char *[]){old}, 1);
    CHECK(files_reading() && str_eq(act_last(), "Imported 2 letters into Old import"));
    CHECK(COMES(says("Imported 2 letters into Old import"))); // and not those of the time before as well
    COMES(!files_reading());
    // The window is closed meanwhile, and the program goes on: they are brought in all the same
    char *shut = file("shut.csv", "Name,Email\nZaza,zaza@import.example\n");
    bring_over((char *[]){shut}, 1);
    UI *ui = app.ui;
    app.ui = NULL;
    COMES(!files_reading());
    app.ui = ui;
    CHECK(contact_by_email("zaza@import.example"));
    // Nobody was there to be told of that one, and it does not count for the next
    char *next = file("next.csv", "Name,Email\nKeti,keti@import.example\n");
    quiet();
    bring_over((char *[]){next}, 1);
    CHECK(COMES(says("Imported")) && says("Imported 1 contact"));
    // The accounts are removed meanwhile: there is no place for them, and that is said
    char *late = file("late.csv", "Name,Email\nMzia,mzia@import.example\n");
    bring_over((char *[]){late}, 1);
    while (account_count()) account_remove(account_at(0)->id);
    CHECK(COMES(says("This account is no longer here.")) && !contact_by_email("mzia@import.example"));
    // The program ends meanwhile: nothing holds it up
    bring_over((char *[]){book}, 1);
    free(more), free(again), free(shut), free(next), free(late);
    free(book), free(dates), free(old);
    app_end();
    char cmd[80];
    snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
    if (system(cmd)) bad++;
    puts(bad ? "FAILED" : "ok");
    return bad != 0;
}
