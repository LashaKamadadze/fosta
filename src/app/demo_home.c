// The demo's own folders. Whoever looks around turns everything on and off, makes keys, sets a passphrase: all of that stays in
// there and goes with it, and the settings, keys and keyring of the person are as they were (dirs_apart in base.h). It begins
// with a copy of the settings, for whoever reads large text or Georgian does so here too.
// The folder lies beside the files that are handed to other programs, where the program may write (self.c). Its name is made like
// theirs, so what a crash leaves is swept away with what it leaves of those (handed_sweep in reader_data.c)
#include "app/prefs.h"
#include "app/reader.h"
#include "pim/pim.h"
#include <ftw.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[1100];
static int gone(const char *path, const struct stat *st, int kind, struct FTW *at) { (void)st, (void)kind, (void)at; return remove(path), 0; }
static void go(void *unused) { (void)unused; nftw(root, gone, 16, FTW_DEPTH | FTW_PHYS); }
static void clear(void) { if (*root) run_outside(go, NULL); }
// What was read from the other folders and is still in memory. Keys, the lock and the emoji look by themselves
static void read_anew(void) {
    pgp_autocrypt_anew();
    spell_words_anew();
}
void demo_home_begin(void) {
    char all[1000], path[1200];
    Buf settings = {0};
    static bool once;
    handed_dir(all, sizeof all);
    snprintf(root, sizeof root, "%s/%d-0", all, (int)getpid());
    clear(); // of one with our number that did not end well
    dir_own(path, DIR_CONFIG);
    snprintf(path + strlen(path), sizeof path - strlen(path), "/settings");
    read_file(path, &settings);
    make_dirs(all), chmod(all, 0700);
    dirs_apart(root);
    snprintf(path, sizeof path, "%.1100s/settings", dir_config());
    if (settings.n) write_file(path, settings.p, settings.n, 0600);
    buf_free(&settings);
    read_anew();
    if (!once) atexit(clear);
    once = true;
}
void demo_home_end(void) {
    prefs_leave(); // a page of the settings may still show keys
    settings_forget();
    dirs_apart(NULL);
    clear();
    read_anew();
    settings_anew();
    cache_limit_apply();
}
