// uses: base/base.c base/loop.c app/settings.c app/tr.c app/tr_ka.c app/lock.c crypto/hash.c
// The passphrase of the app lock: set, checked, changed, taken away.
#include "app/prefs.h"
#include "crypto/crypto.h"
#include <assert.h>
#include <sys/stat.h>
#include <time.h>
static void lock_got(void *to, int why) { *(int *)to = why; }
static bool set_lock(const char *pass) { int why = -1; lock_set(pass, lock_got, &why); return !why; } // alone it is written at once

// The view is not what is tested here
App app;
#define NOT_HERE(ret, name, ...) ret name(__VA_ARGS__) { abort(); }
NOT_HERE(void, ui_repaint, UI *u UNUSED)
NOT_HERE(void, ui_repaint_in, UI *u UNUSED, double s UNUSED)
NOT_HERE(void, ui_focus, UI *u UNUSED, Id i UNUSED)
NOT_HERE(Id, ui_id, UI *u UNUSED, const char *f UNUSED, ...)
NOT_HERE(int, ui_field, UI *u UNUSED, Id i UNUSED, Rect r UNUSED, Buf *b UNUSED, FieldOpt o UNUSED)
NOT_HERE(bool, ui_button, UI *u UNUSED, Id i UNUSED, Rect r UNUSED, Icon c UNUSED, const char *l UNUSED, int f UNUSED)
NOT_HERE(float, ui_button_width, UI *u UNUSED, Icon c UNUSED, const char *l UNUSED, int f UNUSED)
NOT_HERE(void, ui_text, UI *u UNUSED, Rect r UNUSED, Type t UNUSED, Color c UNUSED, int a UNUSED, const char *s UNUSED)
NOT_HERE(void, ui_textf, UI *u UNUSED, Rect r UNUSED, Type t UNUSED, Color c UNUSED, int a UNUSED, const char *s UNUSED, ...)
NOT_HERE(void, dl_rect, DrawList *d UNUSED, Rect r UNUSED, Color c UNUSED, float x UNUSED)
NOT_HERE(void, dl_shadow, DrawList *d UNUSED, Rect r UNUSED, float a UNUSED, float b UNUSED, float c UNUSED, Color e UNUSED)
NOT_HERE(Rect, cut_right, Rect *r UNUSED, float w UNUSED)
NOT_HERE(void, stamp_view, Rect r UNUSED, const Addr *w UNUSED, float c UNUSED, i64 d UNUSED)
NOT_HERE(Account *, pref_own_at, int i UNUSED)
NOT_HERE(float, pref_line, Type t UNUSED)
NOT_HERE(bool, prefs_unfinished, void)
NOT_HERE(bool, quit_asked, void)
NOT_HERE(void, pref_wipe, Buf *b UNUSED)
NOT_HERE(Type, pref_fit, const char *s UNUSED, float w UNUSED, Type f UNUSED, bool x UNUSED)
NOT_HERE(TextStyle, ui_type, UI *u UNUSED, Type t UNUSED)
NOT_HERE(float, dl_paragraph, DrawList *d UNUSED, TextStyle t UNUSED, Rect r UNUSED, float l UNUSED, int m UNUSED, Color c UNUSED, const char *s UNUSED, int n UNUSED)
NOT_HERE(float, text_width_l, DrawList *d UNUSED, TextStyle t UNUSED, const char *s UNUSED, int n UNUSED)

extern int lock_rounds;
int main(void) {
    lock_rounds = 5000;
    char dir[] = "/tmp/fosta-lock-XXXXXX", path[1200];
    assert(mkdtemp(dir));
    setenv("XDG_DATA_HOME", dir, 1);
    assert(!lock_enabled());
    assert(set_lock("ღია კარი 7") && lock_enabled());
    double t = now_s();
    assert(lock_check("ღია კარი 7"));
    printf("one try takes %.2f s\n", now_s() - t);
    assert(!lock_check("ღია კარი 8") && !lock_check(""));
    snprintf(path, sizeof path, "%s/fosta/lock", dir);
    struct stat st;
    assert(!stat(path, &st) && (st.st_mode & 0777) == 0600);
    Buf a = {0}, b = {0};
    assert(read_file(path, &a) && !strstr(a.p, "7\n7") && str_starts(a.p, "pbkdf2-sha256 "));
    assert(set_lock("ღია კარი 7") && read_file(path, &b) && strcmp(a.p, b.p)); // another salt every time
    // Against another program's PBKDF2 (python3 -c "hashlib.pbkdf2_hmac('sha256', b'secret', bytes(range(16)), 1000).hex()")
    const char *made = "pbkdf2-sha256 1000 000102030405060708090a0b0c0d0e0f 4efb2bbb6d2eb58ea8deaed54417ae2fd87fd50a8a8568709363da60d4560606\n";
    assert(write_file(path, made, strlen(made), 0600) && lock_check("secret") && !lock_check("Secret"));
    // A damaged file does not open the door
    assert(write_file(path, "pbkdf2-sha256 1000 00", 21, 0600) && !lock_check("secret"));
    assert(set_lock(NULL) && !lock_enabled() && lock_check("anything"));
    char cmd[1200];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    buf_free(&a);
    buf_free(&b);
    return system(cmd);
}
