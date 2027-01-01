// uses: base/base.c base/loop.c mail/parts.c mail/plain.c crypto/*.c draw/image.c draw/inflate.c pim/smime*.c pim/pgp*.c pim/mime*.c pim/charset.c sys/wire.c sys/conn.c sys/bus.c sys/notify.c sys/tray.c sys/dh.c sys/tpm.c sys/secret.c sys/uri.c sys/nodump.c sys/portal.c sys/instance.c sys/events.c sys/keyring.c sys/a11y.c sys/self.c sys/box.c sys/box_lock.c
// Two processes import the same certificate with its private key at the same moment, with the real store of passwords. Whatever each of them says: a key that is said to be
// saved can be opened afterwards. And one that is deleted meanwhile leaves no key file behind that nothing opens
#include "pim/pim.h"
#include "pim/smime_int.h"
#include "sys/sys.h"
#include "sys/tpm.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

Mime *mime_foreign(const char *p, size_t n, Email **mail) { (void)mail; return mime_parse(p, n); }
static const char letters[] = {
#embed "pgp/smime-samples.txt" suffix(, 0)
};
// They are never in step by themselves. So a new key takes a moment, for the second one a longer one; and for the first one the file with the key does
static int slow; // 1, 2: which of the two processes this is
ssize_t getrandom(void *p, size_t n, unsigned flags) { if (slow && n == 32) usleep(slow * 40000u); return syscall(SYS_getrandom, p, n, flags); }
static int no_access; // what asking for a .p8 says
int access(const char *path, int how) { if (no_access && str_ends(path, ".p8")) { errno = no_access; return -1; } const int is = (int)syscall(SYS_faccessat, AT_FDCWD, path, how); if (slow > 2 && str_ends(path, ".p8")) usleep((unsigned)slow * 15000); return is; }
int rename(const char *from, const char *to) { if (slow == 1 && str_ends(to, ".p8")) usleep(120000); return (int)syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, 0); }
static int bad;
#define CHECK(x) do { if (!(x)) bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } while (0)
static int keys, open_; // the key files that are there, and those that open
static bool opens(void) { // there are some, and every one does
    StoredCerts s = {0};
    static PrivKey k;
    smime_store_load(&s);
    keys = open_ = 0;
    for (int i = 0; i < s.n; i++) if (s.v[i].key.n) keys++, open_ += smime_store_unlock(&s.v[i], &k);
    smime_store_free(&s);
    return keys && keys == open_;
}
static void delete_all(void) {
    CertInfo of[8];
    for (int n = smime_certs(of, 8), i = 0; i < n && i < 8; i++) smime_delete(of[i].fingerprint, true);
}
int main(void) {
    char dir[] = "/tmp/fosta-twice-XXXXXX", err[CRYPT_ERR], cmd[100], root[100];
    if (!mkdtemp(dir)) return 2;
    static const char *const vars[] = {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR"};
    for (int i = 0; i < COUNT(vars); i++) setenv(vars[i], dir, 1);
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/bus", 1);
    secret_tpm_path = NULL;
    const char *p = strstr(letters, "\n=== 9216 5.5\n"), *pem = strstr(letters, "\n=== 9216 3.1\n") + 14, *end = strstr(pem, "\n=== ");
    snprintf(root, sizeof root, "%s/roots.pem", dir);
    write_file(root, pem, (size_t)(end + 1 - pem), 0600);
    setenv("SSL_CERT_FILE", root, 1);
    Buf der = {0};
    if (!p || !pem_next(&p, letters + sizeof letters - 1, "PKCS12", &der)) return 2;
    CHECK(smime_import((u8 *)der.p, der.n, "bob", err) && opens());
    int both = 0;
    for (int round = 0; round < 24; round++) {
        delete_all();
        CHECK(!opens() && !keys);
        int go[2];
        pid_t c[2];
        if (pipe(go)) return 2;
        for (int i = 0; i < 2; i++) if (!(c[i] = fork())) {
            char one;
            close(go[1]);
            if (read(go[0], &one, 1)) {} // both at once
            slow = i + 1;
            if (i && round % 2) { usleep((unsigned)round * 10000); delete_all(); _exit(1); } // every other time the second one deletes it
            _exit(!smime_import((u8 *)der.p, der.n, "bob", err));
        }
        close(go[0]), close(go[1]);
        int said = 0, st;
        for (int i = 0; i < 2; i++) { st = 1; CHECK(c[i] > 0 && waitpid(c[i], &st, 0) == c[i]); said += !st; }
        if (round % 2 == 0) CHECK(said == 2 && opens());
        else { opens(); CHECK(keys == open_); } // it is there and opens, or it is not there
        both += said == 2;
    }
    // A certificate without a key is deleted, which needs no question, while the other one brings its private key: that stays, or it came afterwards
    for (int round = 0; round < 12; round++) {
        delete_all();
        CHECK(smime_import((u8 *)der.p, der.n, "bob", err));
        CertInfo of[8];
        int n = MIN(smime_certs(of, 8), 8), go[2];
        for (int i = 0; i < n; i++) { char p8[400]; snprintf(p8, sizeof p8, "%s/fosta/keys/%s.p8", dir, of[i].fingerprint); unlink(p8); }
        CHECK(!opens() && !keys);
        pid_t c[2];
        if (pipe(go)) return 2;
        for (int i = 0; i < 2; i++) if (!(c[i] = fork())) {
            char one;
            close(go[1]);
            if (read(go[0], &one, 1)) {}
            if (!i) _exit(!smime_import((u8 *)der.p, der.n, "bob", err));
            slow = 3 + round; // it has seen that there is no key, and takes its time
            for (int k = 0; k < n; k++) smime_delete(of[k].fingerprint, false);
            _exit(0);
        }
        close(go[0]), close(go[1]);
        int st = 1;
        CHECK(waitpid(c[0], &st, 0) == c[0]);
        const bool said = !st;
        CHECK(waitpid(c[1], &st, 0) == c[1]);
        CHECK(said && opens() && keys == n);
    }
    // Whether there is a private key cannot be told: then nothing is deleted
    CertInfo of[8];
    const int n = MIN(smime_certs(of, 8), 8);
    no_access = EIO;
    for (int i = 0; i < n; i++) CHECK(!smime_delete(of[i].fingerprint, false) && !smime_delete(of[i].fingerprint, true));
    no_access = 0;
    CHECK(n && opens() && keys == n);
    buf_free(&der);
    snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
    if (system(cmd)) bad++;
    printf("both at once: %d times, %d wrong\n", both, bad);
    return bad != 0;
}
