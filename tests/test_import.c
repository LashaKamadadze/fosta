// uses: app/[a-l]*.c app/[n-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// Several kinds of files at once, given to "Import from another program": each says what came of it, and what was left out.
#include "app/prefs.h"
#include "app/contacts.h"
#include "app/shell.h"
#include "steady.h"
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/stat.h>
static void lock_got(void *to, int why) { *(int *)to = why; }
static bool set_lock(const char *pass) { int why = -1; lock_set(pass, lock_got, &why); return !why; } // alone it is written at once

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
static bool press(const char *name, const char *role) {
    Rect r;
    for (double end = now_s() + STEADY; !ui_access_find(app.ui, name, role, &r);) { if (now_s() > end) return false; run(.02); }
    const float x = r.x + r.w / 2, y = r.y + r.h / 2;
    headless_event(app.win, &(Event){.type = EV_MOTION, .x = x, .y = y});
    run(.05);
    for (int down = 1; down >= 0; down--) headless_event(app.win, &(Event){.type = EV_BUTTON, .x = x, .y = y, .button = BTN_LEFT, .down = down, .clicks = 1});
    run(.15);
    return true;
}
static bool dialog_says(const char *title, const char *words) {
    int n;
    const AccessNode *v = ui_access_nodes(app.ui, &n);
    for (int i = 0; i < n; i++) if (str_eq(v[i].role, "dialog") && str_eq(v[i].name, title)) return v[i].value && str_eq(v[i].value, words);
    return false;
}
static void quiet(void) { // until the messages have gone
    double since = now_s(); // between two frames nothing is named for a moment
    COMES((says("Imported") ? (since = now_s()) : 0, now_s() - since > .5));
}

// A folder on a stick or in the network. slow: whoever asks there for a name waits; broken: and hears of an error. fold: it does not tell large letters from small ones. Three seconds at most, so that a window that
// waits is red and not stuck
static char away[300], fold[300];
static atomic_bool slow, broken;
static atomic_int asked, by_window;
int lstat(const char *restrict path, struct stat *restrict st) {
    if (*away && str_starts(path, away)) {
        atomic_fetch_add(&asked, 1);
        if (gettid() == getpid()) atomic_fetch_add(&by_window, 1);
        for (double end = now_s() + 3; slow && now_s() < end;) usleep(1000);
        if (broken) { errno = EIO; return -1; }
    }
    if (*fold && str_starts(path, fold)) {
        DIR *d = opendir(fold);
        bool is = false;
        for (struct dirent *e; d && (e = readdir(d));) is |= str_ieq(e->d_name, strrchr(path, '/') + 1);
        if (d) closedir(d);
        errno = ENOENT;
        return is ? fstatat(AT_FDCWD, fold, st, 0) : -1;
    }
    return fstatat(AT_FDCWD, path, st, AT_SYMLINK_NOFOLLOW);
}
char *realpath(const char *restrict path, char *restrict out) {
    if (*away && str_starts(path, away)) {
        if (gettid() == getpid()) atomic_fetch_add(&by_window, 1);
        for (double end = now_s() + 3; slow && now_s() < end;) usleep(1000);
    }
    char *is = canonicalize_file_name(path);
    if (!is || !out) return is;
    strcpy(out, is), free(is);
    return out;
}
static int files_in(const char *folder) { int n = -2; DIR *d = opendir(folder); while (d && readdir(d)) n++; if (d) closedir(d); return n; }
static void quiet_out(void) { // until nothing is said any more of an export before this one
    double since = now_s();
    COMES((says("Exported ") || says("Another export") ? (since = now_s()) : 0, now_s() - since > .5));
}
static bool says_too(const char *text, const char *and) { // anywhere in one message
    int n;
    const AccessNode *v = ui_access_nodes(app.ui, &n);
    for (int i = 0; i < n; i++) if (str_eq(v[i].role, "alert") && strstr(v[i].name, text) && strstr(v[i].name, and)) return true;
    return false;
}
static void away_out(void) {
    char path[400];
    Buf b = {0};
    quiet_out();
    // The folder does not answer: the window goes on, says so, and who quits is asked. Nothing is written before it is known what lies there
    snprintf(away, sizeof away, "%s/stick", dir);
    CHECK(!mkdir(away, 0700));
    slow = true;
    double at = now_s(), most = 0;
    int all = 0;
    for (int i = 0; i < box_count(); i++) all += mail_list(&(Query){.box = box_at(i)->id, .account = box_at(i)->account}).n;
    export_to(away, NULL);
    // Meanwhile a letter goes into a mailbox that was made after it began, and a calendar is deleted: the one is in it all the same, and of the other it is said
    const Mailbox *from = NULL;
    for (int i = 0; i < box_count() && !from; i++) if (box_at(i)->role == ROLE_INBOX) from = box_at(i);
    const int moved = mail_list(&(Query){.box = from->id, .account = from->account}).v[0];
    act_move((int[]){moved}, 1, box_create(from->account, "Made meanwhile", 0));
    char lost[200], too[200], counted[100];
    snprintf(lost, sizeof lost, "%s", cal_at(0)->name), snprintf(too, sizeof too, "%s", cal_at(1)->name);
    for (int i = 0; i < 2; i++) cal_delete(cal_at(0)->id, false);
    CHECK(now_s() - at < .5);
    bool said = false;
    for (const double end = now_s() + 2.3; now_s() < end && (at = now_s());) run(.02), most = MAX(most, now_s() - at), said |= says("Still saving. The disk answers slowly.");
    CHECK(said && asked && !by_window && exports_busy() && forms_unsaved());
    CHECK(most < .5 || (printf("    the window stood still for %.1f s\n", most), false));
    CHECK(!files_in(away));
    export_to(away, NULL);
    CHECK(COMES(says("Another export is still going on.")));
    // Nor does it wait for a file there that is opened with Fosta: the letter with it comes when the folder answers
    snprintf(path, sizeof path, "%s/plan.txt", away);
    CHECK(write_file(path, "Plan", 4, 0600));
    at = now_s();
    second_start(2, (char *[]){"fosta", path}, NULL, NULL);
    run(.3);
    CHECK(now_s() - at < 1 && !by_window && !ui_access_find(app.ui, "plan.txt", NULL, &(Rect){0}));
    slow = false;
    CHECK(COMES(ui_access_find(app.ui, "plan.txt", NULL, &(Rect){0})));
    snprintf(counted, sizeof counted, "Exported %d letters", all);
    CHECK(COMES(!exports_busy() && !loop_asides()) && COMES(says(counted)) && files_in(away) > cal_count());
    CHECK(says_too(lost, "is not there any more") && says_too(too, lost));
    // It answers with an error: nobody knows what lies there, and nothing is written
    const int had = files_in(away);
    quiet_out();
    broken = true;
    export_to(away, NULL);
    CHECK(COMES(!exports_busy() && !loop_asides()));
    run(.3);
    CHECK(files_in(away) == had && !says("Exported "));
    broken = false;
    *away = 0;
    // One where files can be made and not listed, and one that does not tell large letters from small ones: what lies there stays
    for (int way = 0; way < 2; way++) {
        char folder[300];
        snprintf(folder, sizeof folder, "%s/%s", dir, way ? "fold" : "blind");
        snprintf(path, sizeof path, "%s/%s", folder, way ? "CONTACTS.VCF" : "contacts.vcf");
        CHECK(!mkdir(folder, 0700) && write_file(path, "of last year", 12, 0600));
        if (way) snprintf(fold, sizeof fold, "%s", folder); else CHECK(!chmod(folder, 0300));
        quiet_out();
        export_to(folder, NULL);
        CHECK(COMES(!exports_busy() && !loop_asides()) && COMES(says("Exported ")));
        *fold = 0;
        chmod(folder, 0700);
        b.n = 0;
        CHECK(read_file(path, &b) && b.n == 12 && !memcmp(b.p, "of last year", 12));
        snprintf(path, sizeof path, "%s/contacts 2.vcf", folder);
        CHECK(!access(path, F_OK));
        snprintf(path, sizeof path, "%s/contacts.vcf", folder);
        CHECK(!way || access(path, F_OK));
    }
    buf_free(&b);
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
    run(.3);
    CHECK(!says("“book.csv”: ") && !says("“dates.ics”: ") && !says("“Old import”: ")); // all three are in: the bar names none of them as one that could not be read
    quiet();
    // Again: they are known. What an import before this one left out is not told again
    bring_over((char *[]){book}, 1);
    CHECK(COMES(says("There were no new contacts in this file. 1 line had no name, address or number.")) && !says("Imported"));
    bring_over((char *[]){dates}, 1);
    CHECK(COMES(says("There were no new events in this file.")) && !says("Imported"));

    // Two at once: one after the other, in their order. Behind the lock nothing is brought in, only afterwards
    quiet();
    char *more = file("more.csv", "Name,Email\nNana,nana@import.example\n"), *again = file("again.csv", "Name,Email\nNana,nana@import.example\nLela,lela@import.example\n");
    CHECK(set_lock("correct horse")); // without one the lock opens by itself
    app.locked = true;
    bring_over((char *[]){more}, 1);
    bring_over((char *[]){again}, 1);
    run(1.5);
    CHECK(files_reading() && !contact_by_email("nana@import.example"));
    app.locked = false;
    CHECK(set_lock(NULL));
    CHECK(COMES(says("Imported 1 contact, 1 was there already")));
    CHECK(!files_reading() && contact_by_email("nana@import.example") && contact_by_email("lela@import.example"));
    // Everything goes out: no two mailboxes or calendars into one file (735)
    quiet();
    const int one = account_at(0)->id, two = account_at(1)->id, up = box_create(one, "Projects x", 0), other = box_create(one, "House x", 0);
    const struct { const char *name; int parent; } NAMES[] = {{"Invoices", up}, {"Invoices", other}, {"a/b", 0}, {"a-b", 0}, {"Bills", 0}, {"BILLS", 0}, {"\xE1\x83\x90\xE1\x83\x91", 0}};
    char err[256] = "", all[300], cmd[700];
    for (int i = 0; i < COUNT(NAMES); i++) {
        char text[200], name[20];
        snprintf(name, sizeof name, "out%d.eml", i);
        snprintf(text, sizeof text, "From: a@x.example\nSubject: Out %d\nMessage-ID: <out%d@x.example>\n\nWords\n", i, i);
        char *f = file(name, text);
        CHECK(mail_import(f, box_create(one, NAMES[i].name, NAMES[i].parent), err));
        free(f);
    }
    for (int i = 0; i < 2; i++) cal_save(&(Calendar){.account = i ? two : one, .name = "Same", .visible = true, .color = 0xFF000000});
    snprintf(all, sizeof all, "%s/all", dir);
    CHECK(!mkdir(all, 0700));
    export_to(all, NULL);
    CHECK(COMES(says("Exported ")) && !exports_busy());
    int found[COUNT(NAMES)] = {0}, letters = 0, dates_ = 0, said = 0;
    DIR *d = opendir(all);
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s", all, e->d_name);
        dates_ += str_ends(e->d_name, ".ics");
        Buf b = {0};
        if (!str_ends(e->d_name, ".mbox") || !read_file(path, &b)) continue;
        for (const char *s = b.p; (s = strstr(s, "\nX-Mozilla-Status: ")); s++) letters++;
        for (int i = 0; i < COUNT(NAMES); i++) { char sub[40]; snprintf(sub, sizeof sub, "Subject: Out %d\n", i); found[i] += strstr(b.p, sub) != NULL; }
        buf_free(&b);
    }
    if (d) closedir(d);
    for (int i = 0; i < COUNT(NAMES); i++) CHECK(found[i] == 1);
    for (int i = 1; i < 5000 && !said; i++) { char t[100]; snprintf(t, sizeof t, "Exported %d letters", i); if (says(t)) said = i; }
    CHECK((said == letters && letters > 50) || (printf("    %d said, %d in the files\n", said, letters), false));
    CHECK(dates_ == cal_count());
    static const char *const FILES[] = {"Projects x - Invoices.mbox", "House x - Invoices.mbox", "a-b.mbox", "a-b 2.mbox"};
    for (int i = 0; i < COUNT(FILES); i++) { char path[600]; snprintf(path, sizeof path, "%s/%s %s", all, account_at(0)->email, FILES[i]); CHECK(!access(path, F_OK)); }
    // Into the same folder once more: what lies there may have letters that are gone by now, and stays as it is (844)
    quiet();
    char first[700];
    snprintf(first, sizeof first, "%s/%s a-b.mbox", all, account_at(0)->email);
    CHECK(write_file(first, "of last year", 12, 0600));
    int before = 0, after = 0, people = 0;
    if ((d = opendir(all))) { while (readdir(d)) before++; closedir(d); }
    export_to(all, NULL);
    CHECK(COMES(!exports_busy()) && COMES(says("Exported ")));
    if ((d = opendir(all))) { for (struct dirent *e; (e = readdir(d));) after++, people += str_starts(e->d_name, "contacts"); closedir(d); }
    Buf kept = {0};
    CHECK(read_file(first, &kept) && str_eq(kept.p, "of last year"));
    buf_free(&kept);
    CHECK((after - 2 == 2 * (before - 2) && people == 2) || (printf("    %d files, then %d\n", before - 2, after - 2), false));
    away_out();
    // An empty line before the first letter is no reason to take the whole file for one letter (750)
    quiet();
    char *late_ = file("late.mbox", "\nFrom a@x.example Sat Jan  4 10:00:00 2025\nFrom: A <a@x.example>\nSubject: L1\n\nWords\n\nFrom a@x.example Sat Jan  4 11:00:00 2025\nFrom: A <a@x.example>\nSubject: L2\n\nWords\n");
    bring_over((char *[]){late_}, 1);
    CHECK(COMES(says("Imported 2 letters into late")));
    free(late_);
    // Two files, two mailboxes: each says its own number (845)
    quiet();
    char *pair[2] = {file("Pair one", "From a@x.example Sat Jan  4 10:00:00 2025\nFrom: A <a@x.example>\nSubject: P1\n\nWords\n\nFrom a@x.example Sat Jan  4 11:00:00 2025\nFrom: A <a@x.example>\nSubject: P2\n\nWords\n"),
                     file("Pair two", "From a@x.example Sat Jan  4 10:00:00 2025\nFrom: A <a@x.example>\nSubject: P3\n\nWords\n")};
    bring_over(pair, 2);
    CHECK(COMES(says("Imported 2 letters into Pair one")) && COMES(says("Imported 1 letter into Pair two")));
    free(pair[0]), free(pair[1]);
    // Many letters are taken in slices. Whoever quits meanwhile is asked, and hears what it is about; when they are through nobody is (706)
    quiet();
    Buf many = {0};
    for (int i = 0; i < 6000; i++) buf_fmt(&many, "From a@x.example Sat Jan  4 10:00:00 2025\nFrom: A <a@x.example>\nSubject: Many %d\nMessage-ID: <many%d@x.example>\nDate: Sat, 4 Jan 2025 10:00:00 +0400\n\nWords\n\n", i, i);
    char *lots = file("Many", many.p);
    buf_free(&many);
    bring_over((char *[]){lots}, 1);
    CHECK(imports_busy() && !files_reading() && forms_unsaved());
    app_quit();
    CHECK(!app_run.quitting);
    CHECK(COMES(dialog_says("Leave without saving?", "The import is not finished. Letters that have not reached the server yet will be missing there.")));
    CHECK(press("Cancel", "button"));
    COMES(!imports_busy());
    CHECK(!forms_unsaved() && !app_run.quitting);
    free(lots);
    // Letters are not made to wait behind them
    quiet();
    bring_over((char *[]){more}, 1);
    bring_over((char *[]){old}, 1);
    CHECK(files_reading() && !mail_imported());
    CHECK(COMES(says("There were no new letters. 2 were there already."))); // the same file once more (734)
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
    snprintf(cmd, sizeof cmd, "rm -r '%s'", dir);
    if (system(cmd)) bad++;
    puts(bad ? "FAILED" : "ok");
    return bad != 0;
}
