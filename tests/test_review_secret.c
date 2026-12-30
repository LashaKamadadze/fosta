// uses: base/base.c base/loop.c crypto/hash.c crypto/aead.c sys/wire.c sys/conn.c sys/dh.c sys/tpm.c sys/secret.c
// Passwords, when the keyring is there but does not do its work. Needs dbus-daemon.
#include "review.h"
#include "sys_help.h"
#include "sys/sys.h"
#include "sys/tpm.h"
#include <poll.h>

// Owns the name of the keyring and refuses everything, as one does that is just starting, or stuck
static pid_t broken_keyring(void) {
    fflush(stdout);
    pid_t p = fork();
    if (p) return p;
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    char *address = dbus_session_address();
    Conn *c = conn_open(address, STEADY);
    if (!c) _exit(1);
    Msg *m = msg_call("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName");
    msg_put(m, "su", "org.freedesktop.secrets", 4u);
    msg_free(conn_call(c, m, STEADY, NULL, NULL));
    write_text(in_tmp("ready"), "", 0600);
    for (;;) {
        for (Msg *q; (q = conn_next(c)); msg_free(q))
            if (q->type == MSG_CALL) conn_send(c, msg_error(q, "org.freedesktop.DBus.Error.Failed", "not now"));
        if (c->broken) _exit(0);
        conn_wait(c, POLLIN, now_s() + 60);
        conn_fill(c);
    }
}
int main(void) {
    new_home();
    secret_tpm_path = NULL;
    if (!in_path("dbus-daemon")) { puts("skipped: no dbus-daemon"); end_home(); return 0; }
    pid_t bus = start_bus(NULL), ring = broken_keyring();
    if (!HAPPENS(!access(in_tmp("ready"), F_OK))) die("the false keyring does not start");
    const char *store = in_tmp("data/fosta/secrets/store");
    bool ok = secret_set("nino@example.org/1", "password", "hunter2");
    HOLDS(!ok || access(store, F_OK), "the keyring is there and refuses: the password goes into the file, secret_set says all is well, and nobody is told");
    HOLDS(secret_store() != SECRET_FILE || !ok, "and from then on everything stays in the file, though the keyring works again");
    secret_del("nino@example.org/1", "password");
    char *v = secret_get("nino@example.org/1", "password");
    HOLDS(!v, "deleted is deleted");
    free(v);
    stop(&ring);
    stop(&bus);

    // Without any keyring the file is right. What is it worth on a machine without a chip we may use?
    HOLDS(secret_set("a", "password", "hunter2"), "the file");
    struct stat st;
    HOLDS(!stat(in_tmp("data/fosta/secrets/store"), &st) && (st.st_mode & 0777) == 0600, "mode of the file");
    Buf b = {0};
    read_file(in_tmp("data/fosta/secrets/store"), &b);
    HOLDS(!memmem(b.p, b.n, "hunter2", 7) && b.n > 10 && b.p[9] == 'M', "sealed with the machine's id alone, and it says so");
    buf_free(&b);
    end_home();
    return review_end();
}
