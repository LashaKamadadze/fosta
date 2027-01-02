// uses: base/base.c base/loop.c crypto/aead.c crypto/hash.c crypto/base64.c crypto/curve.c
// The encrypted files of the engine, when the key is not to be had, or someone changed them.
#include "../src/mail/store.c"
#include "review.h"
#include <sys/wait.h>

static char *kept;       // stands in for the keyring
static bool shut;        // it is there, but does not answer just now
static bool set_works;   // while shut, writing works all the same (another try, a moment later)
bool secret_set(const char *a, const char *k, const char *v) {
    (void)a; (void)k;
    if (shut && !set_works) return false;
    free(kept);
    kept = xstrdup(v);
    return true;
}
char *secret_get(const char *a, const char *k) { (void)a; (void)k; return shut || !kept ? NULL : xstrdup(kept); }
char *secret_read(const char *a, const char *k, SecretStatus *status) { char *s = secret_get(a, k); if (status) *status = s ? SECRET_READ : shut ? SECRET_LATER : SECRET_ABSENT; return s; }
const char *secret_why(void) { return shut ? "The keyring is locked." : ""; }
void secret_del(const char *a, const char *k) { (void)a; (void)k; free(kept); kept = NULL; }

static char dir[] = "/tmp/fosta-review-XXXXXX";
static void next_start(void) { wipe(master, 32); have_master = false; } // as if the program had been started anew
static bool has(const char *name, const char *key) {
    Db *s = jmap_db_open(name);
    bool yes = jmap_db_has(s, key);
    jmap_db_loaded(s);
    jmap_db_close(s);
    return yes;
}
static void write_db(const char *name, int commits) {
    Db *s = jmap_db_open(name);
    for (int i = 0; i < commits; i++) {
        char k[20];
        snprintf(k, sizeof k, "op/%d", i);
        jmap_db_put(s, k, "letter", 6);
        jmap_db_commit(s, true);
    }
    jmap_db_close(s);
}
static void keyring_shut(void) { // the person closed the question of the keyring, or it took too long
    Buf b = {0};
    write_db("local", 3);
    jmap_kept_put("1/file", "attachment", 10);
    shut = true;
    next_start();
    has("local", "op/0");
    jmap_kept_get("1/file", &b);
    HOLDS(has("local", "op/0") == false, "without its key a file is not read");
    shut = false;
    next_start();
    HOLDS(has("local", "op/2"), "one start with the keyring shut, and the letters waiting to be sent are gone (set aside as .unreadable, never read again)");
    HOLDS(jmap_kept_get("1/file", &b) && b.n == 10, "the files of letters not sent yet survive a start with the keyring shut");
    buf_free(&b);

    char *before = xstrdup(kept);
    shut = set_works = true;
    next_start();
    has("other", "x");
    shut = set_works = false;
    HOLDS(str_eq(before, kept), "a key that could not be read is overwritten with a new one: everything under the old one is lost for good");
    free(before);
    next_start();
}
static void changed_files(void) {
    write_db("cut", 5);
    char *path = log_path("cut");
    Buf f = {0};
    read_file(path, &f);
    // The first commit taken out: every other frame is whole and in order
    size_t first = FRAME + get32(f.p + HEAD + 4) + TAG;
    memmove(f.p + HEAD, f.p + HEAD + first, f.n - HEAD - first);
    write_file(path, f.p, f.n - first, 0600);
    Db *s = jmap_db_open("cut");
    HOLDS(jmap_db_damaged(s) || jmap_db_count(s) == 0, "frames missing at the beginning are not noticed (only gaps between two frames are)");
    jmap_db_close(s);
    free(path);
    buf_free(&f);

    write_db("one", 1);
    char *a = log_path("one"), *b = log_path("two");
    rename(a, b);
    HOLDS(!has("two", "op/0"), "a file under another name is taken for that one (the account is not part of the key)");
    free(a);
    free(b);
}
static void nonces(void) { // of everything ever sealed with one key
    write_db("nonce", 300);
    char *path = log_path("nonce");
    Buf f = {0};
    read_file(path, &f);
    int same = 0, n = 0;
    const char *seen[400];
    for (size_t at = HEAD; at + FRAME < f.n && n < 400; at += FRAME + get32(f.p + at + 4) + TAG) {
        for (int i = 0; i < n; i++) same += !memcmp(seen[i], f.p + at + 16, 12);
        seen[n++] = f.p + at + 16;
    }
    HOLDS(n == 300 && !same, "nonces");
    struct stat st;
    HOLDS(!stat(path, &st) && (st.st_mode & 0777) == 0600, "mode of the file");
    free(path);
    buf_free(&f);
}
int main(void) {
    char env[200];
    if (!mkdtemp(dir)) return 1;
    snprintf(env, sizeof env, "%s/data", dir); setenv("XDG_DATA_HOME", env, 1);
    snprintf(env, sizeof env, "%s/cache", dir); setenv("XDG_CACHE_HOME", env, 1);
    keyring_shut();
    changed_files();
    nonces();
    snprintf(env, sizeof env, "rm -rf %s", dir);
    if (system(env)) puts("could not clean up");
    free(kept);
    return review_end();
}
