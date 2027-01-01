// uses: app/[b-l]*.c app/[n-r]*.c app/se*.c app/sharing.c app/shell.c app/sidebar.c app/[t-z]*.c base/*.c crypto/*.c draw/*.c font/*.c html/*.c mail/*.c net/*.c pim/*.c sys/*.c ui/*.c wl/*.c
// Two accounts, and an import into the first that was cut short: from the question to the contacts themselves, the rest goes to the account that it was meant for, or nowhere, and then it is said
#include "../src/app/shared.c"
#include "app_alone.h"
#include "review.h"
#include "steady.h"
#include "mail/model.h"
#include <sys/stat.h>

static int in(int account, const char *name) { int n = 0; for (int i = 0; i < contact_count(); i++) n += contact_at(i)->account == account && contact_at(i)->name && str_starts(contact_at(i)->name, name); return n; }
static bool read_all(void) { return !files_reading() && !act_long_goes(NULL, NULL, NULL); }
static char said[256]; // why it did not come
static void went(char **paths, int n, void *user) { (void)user; char *err = said; *err = 0; for (int i = 0; i < n; i++) contacts_bring(paths[i], err); }
static void rest(const char *dir, int one, int two, int people, const char *end, bool offers) {
    char path[200], name[40];
    Buf b = {0};
    static int turn;
    snprintf(name, sizeof name, "Rest%d ", ++turn), snprintf(path, sizeof path, "%s/rest%d%s", dir, turn, end);
    for (int i = 0; i < people; i++) buf_fmt(&b, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:%s%d\r\nEMAIL:r%d-%d@rest.example\r\nEND:VCARD\r\n", name, i, turn, i);
    FILE *f = fopen(path, "w");
    HOLDS(f && fwrite(b.p, 1, b.n, f) == b.n && !fclose(f), "the file is there");
    buf_free(&b);
    struct stat st;
    stat(path, &st);
    char note[600];
    snprintf(note, sizeof note, "{\"account\":%d,\"files\":[{\"path\":\"%s\",\"mark\":\"%lld %lld.%09ld\",\"set\":\"\"}],\"uids\":[\"rest-first\"]}", two, path, (long long)st.st_size, (long long)st.st_mtim.tv_sec, st.st_mtim.tv_nsec);
    Arena arena = {0};
    book_load(json_parse(&arena, note, strlen(note)));
    account_get(two)->can_contacts = offers;
    HOLDS(contacts_account() == one, "somebody new would go into the other account by now");
    char *paths[] = {path};
    contacts_left_on(); // as contacts_left_question does it
    if (offers || people > 1000) contacts_bring_files(two, paths, 1); else files_read_into(two, paths, 1, went, NULL); // the same way, and here it is looked at what is said
    HOLDS(COMES(read_all()), "the rest is read");
    HOLDS(!in(one, name), "nobody of the rest comes into the other account");
    HOLDS(in(two, name) == (offers ? people : 0), "and into the right one everybody, or nobody");
    if (!offers && people < 1000) HOLDS(strstr(said, "offers no contacts now") && strstr(said, account_get(two)->name ? account_get(two)->name : account_get(two)->email), "it is said why, and of which account");
    JW w = {0};
    jw_obj(&w), book_save(&w), jw_end_obj(&w);
    HOLDS(!offers == (strstr(w.b.p, "rest-first") != NULL), "who came the first time is forgotten only when the rest is there");
    int n;
    free(contacts_left_over(&n));
    account_get(two)->can_contacts = true;
    buf_free(&w.b), arena_free(&arena), unlink(path);
}
static bool book_written; static void wrote(bool ok, const char *err, void *user) { (void)err; (void)user; book_written = ok; }
static void own_again(const char *dir, int one, int two) { // everybody is written out, and the file is read in again by the way of the window: they lie in two accounts, and nobody is there twice
    char path[200];
    snprintf(path, sizeof path, "%s/own.vcf", dir);
    const int n = contact_count();
    HOLDS(contacts_export_then(path, wrote, NULL) && COMES(book_written), "the book is written out");
    char *paths[] = {path};
    for (int k = 0; k < 2; k++) {
        contacts_bring_files(k ? two : one, paths, 1);
        HOLDS(COMES(read_all()) && contact_count() == n, "whoever reads in his own export has nobody twice");
    }
}
static void stopped(const char *dir, int one) { // what was to be read is let go as well: with SAN=1 a path that is forgotten is red
    char path[200];
    snprintf(path, sizeof path, "%s/stopped.vcf", dir);
    FILE *f = fopen(path, "w");
    for (int i = 0; f && i < 20000; i++) fprintf(f, "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Stopped %d\r\nEMAIL:s%d@rest.example\r\nEND:VCARD\r\n", i, i);
    if (f) fclose(f);
    char *paths[] = {path};
    contacts_bring_files(one, paths, 1);
    HOLDS(COMES(act_long_goes(NULL, NULL, NULL)), "it goes in pieces");
    act_long_stop();
    HOLDS(COMES(read_all()) && !in(one, "Stopped "), "stopped, nobody of them is here");
}
int main(void) {
    char dir[] = "/tmp/fosta-rest-XXXXXX", cmd[100];
    if (!mkdtemp(dir)) return 1;
    const char *vars[] = {"HOME", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", 1);
    loop_init();
    if (!plat_init(true)) return 1;
    font_init();
    ui_set_theme(true);
    settings_load();
    mail_init(true);
    app.demo = true;
    HOLDS(account_count() > 1, "there are two accounts");
    const int one = account_at(0)->id, two = account_at(1)->id;
    rest(dir, one, two, 20, ".vcf", true), rest(dir, one, two, 1500, ".vcf", true); // in one go, and in pieces
    rest(dir, one, two, 20, ".vcf", false), rest(dir, one, two, 1500, ".vcf", false);
    // A file whose name does not say what it is is read at once, without the reader beside the window: the account goes along there, too
    char path[200];
    snprintf(path, sizeof path, "%s/addresses", dir);
    FILE *f = fopen(path, "w");
    if (f) fputs("BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Unnamed file\r\nEMAIL:un@rest.example\r\nEND:VCARD\r\n", f), fclose(f);
    char *paths[] = {path};
    files_read_into(two, paths, 1, went, NULL);
    HOLDS(COMES(read_all()) && in(two, "Unnamed file") == 1 && !in(one, "Unnamed file"), "a file without an ending goes into the account that was named, too");
    own_again(dir, one, two);
    stopped(dir, one);
    mail_shutdown();
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) puts("could not clean up");
    return review_end();
}
