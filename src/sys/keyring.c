// Tells when the keyring comes, goes, is locked or unlocked. It may well start
// after us: KeePassXC is opened by hand, and sessions start gnome-keyring late.
#include "base/loop.h"
#include "sys/parts.h"
#include "sys/sys.h"

#define SERVICE "org.freedesktop.secrets"
#define ROOT "/org/freedesktop/secrets"

typedef struct { LoopFn fn; void *user; } Watcher;
static struct { Vec(Watcher) v; int settle; bool started, there; } K;

static void tell(void *user) {
    (void)user;
    K.settle = 0;
    for (int i = 0; i < K.v.n; i++) K.v.v[i].fn(K.v.v[i].user);
}
static void soon(void) { // it takes a moment to offer its collections, and several signals come for one thing
    if (!K.settle) K.settle = loop_timer(0.3, tell, NULL);
}
static void on_owner(Bus *b, const char *owner, void *user) {
    (void)b; (void)user;
    if (owner || K.there) soon(); // that there is none yet is no news
    K.there = owner != NULL;
}
static void on_signal(Bus *b, const Msg *m, void *user) {
    (void)b; (void)user;
    if (str_starts(m->member, "Collection")) soon();
    else if (!strcmp(m->member, "PropertiesChanged")) {
        Rd r = msg_read(m), props;
        const char *iface;
        if (rd_get(&r, "s", &iface) && !strcmp(iface, "org.freedesktop.Secret.Collection") && rd_into(&r, &props) && rd_find(props, "Locked", &(Rd){0})) soon();
    }
}
void sys_on_keyring(LoopFn fn, void *user) {
    vec_push(&K.v, ((Watcher){fn, user}));
    Bus *b = bus_session();
    if (K.started || !b) return;
    K.started = true;
    bus_watch_name(b, SERVICE, on_owner, NULL); // does not start it
    bus_match(b, SERVICE, ROOT, "org.freedesktop.Secret.Service", NULL, on_signal, NULL);
    bus_match(b, SERVICE, NULL, "org.freedesktop.DBus.Properties", "PropertiesChanged", on_signal, NULL);
}
void keyring_end(void) {
    loop_cancel(K.settle);
    vec_free(&K.v);
    memset(&K, 0, sizeof K);
}
