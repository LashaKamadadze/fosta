// D-Bus, written from its specification. Private to src/sys.
//   Msg   one message: a writer that builds the body, a reader for checked ones
//   Conn  a connection that blocks (secrets use one from any thread)
//   Bus   a connection inside the loop: replies, signals, names, objects
#pragma once
#include "base/base.h"

// ── Messages ────────────────────────────────────────────────────
enum { MSG_CALL = 1, MSG_RETURN, MSG_ERROR, MSG_SIGNAL };
enum { MSG_NO_REPLY = 1, MSG_NO_AUTOSTART = 2, MSG_MAY_ASK = 4 }; // flags; the last lets the service ask for a password
enum { MSG_MAX_DEPTH = 64, MSG_MAX_FDS = 64 };

typedef struct {
    int type, flags;
    u32 serial, reply_to;
    char *path, *iface, *member, *error, *dest, *sender;
    char sig[256];
    Buf body;
    bool swap;                     // the body is in the other byte order
    int *fds, nfds;                // owned
    bool bad;                      // the writer was given something that cannot be sent
    int depth;                     // open containers
    struct { size_t len_at, start; } open[32];
} Msg;

Msg *msg_call(const char *dest, const char *path, const char *iface, const char *member);
Msg *msg_signal(const char *path, const char *iface, const char *member);
Msg *msg_reply(const Msg *to);
Msg *msg_error(const Msg *to, const char *name, const char *text);
void msg_free(Msg *m);

// Writes values by signature. y b n q i: int; u: u32; x: i64; t: u64; d: double; s o g: const char *;
// h: int, duplicated; v: its signature, then its values; as: a NULL-terminated const char *const *;
// ay: const void *, size_t; any other array: written empty (fill one with msg_open_array).
// Text that is not UTF-8 is mended, a bad path or signature makes the message unsendable.
void msg_put(Msg *m, const char *sig, ...);
void msg_open_array(Msg *m, const char *element);
void msg_open_variant(Msg *m, const char *sig);
void msg_open_struct(Msg *m, const char *sig); // sig only at the top; NULL inside an array or variant, also for {..}
void msg_close(Msg *m);            // the innermost open one

typedef struct { const Msg *m; const char *sig, *sig_end, *sig_start; size_t pos, end; bool array, bad; } Rd;
Rd msg_read(const Msg *m);
char rd_type(const Rd *r);         // next type character, 0 at the end
bool rd_more(const Rd *r);
bool rd_get(Rd *r, const char *types, ...); // basic types only, any pointer may be NULL; strings live as long as the message
bool rd_bytes(Rd *r, const u8 **p, size_t *n); // ay
bool rd_into(Rd *r, Rd *sub);      // into an array, struct, dict entry or variant; r moves behind it
bool rd_skip(Rd *r);
bool rd_find(Rd dict, const char *key, Rd *value); // a{sv}: the value, inside its variant
const char *rd_find_str(Rd dict, const char *key); // NULL if absent or not text

bool msg_encode(Msg *m, u32 serial, Buf *out);
size_t msg_size(const u8 head[16]); // length of the whole message, 0: not a message
Msg *msg_decode(const u8 *p, size_t n); // checks everything; NULL if anything is wrong. fds are -1, for the caller to fill in

bool dbus_signature_ok(const char *s, size_t n);
bool dbus_path_ok(const char *s);
bool dbus_interface_ok(const char *s); // error names too
bool dbus_member_ok(const char *s);
bool dbus_name_ok(const char *s);

// ── A connection, blocking ──────────────────────────────────────
typedef struct {
    int fd;
    bool fds_ok, broken;
    char *name;                    // our unique name
    u32 serial;
    Buf in;
    size_t in_at;
    Vec(int) in_fds;
    Vec(struct Outgoing { Buf b; size_t at; int *fds; int nfds; }) out;
    size_t out_bytes;
} Conn;

char *dbus_session_address(void); // malloc'd or NULL
char *dbus_system_address(void);
bool dbus_there(const char *address); // somebody listens, though perhaps does not answer
Conn *conn_open(const char *address, double timeout); // connected, authenticated and named, or NULL
void conn_close(Conn *c);
u32 conn_send(Conn *c, Msg *m);    // takes m; queues and tries to send; the serial, 0 on failure
int conn_flush(Conn *c);           // 1 all sent, 0 more to send, -1 broken
int conn_fill(Conn *c);            // 1 read something, 0 nothing there, -1 broken
Msg *conn_next(Conn *c);           // the next whole message, or NULL
// Sends and waits. Others that arrive go to `other` (which owns them) or are dropped. NULL: time out or broken
Msg *conn_call(Conn *c, Msg *m, double timeout, void (*other)(Msg *m, void *user), void *user);
bool conn_wait(Conn *c, short events, double until); // until: a now_s() time

// ── A connection in the loop ────────────────────────────────────
typedef struct Bus Bus;
typedef void (*ReplyFn)(Bus *b, const Msg *reply, void *user); // MSG_RETURN or MSG_ERROR; exactly once, never from inside bus_call
typedef void (*SignalFn)(Bus *b, const Msg *m, void *user);
typedef void (*NameFn)(Bus *b, const char *owner, void *user); // NULL: nobody has the name

Bus *bus_open(const char *address, bool again); // again: reconnect when the daemon goes away; NULL if it cannot be reached
void bus_close(Bus *b);
bool bus_alive(const Bus *b);
const char *bus_name(const Bus *b);
void bus_send(Bus *b, Msg *m);     // no reply wanted
void bus_call(Bus *b, Msg *m, double timeout, ReplyFn fn, void *user);
Msg *bus_call_wait(Bus *b, Msg *m, double timeout); // blocks; the rest waits its turn
int bus_match(Bus *b, const char *sender, const char *path, const char *iface, const char *member, SignalFn fn, void *user); // NULL: any
void bus_unmatch(Bus *b, int id);
void bus_watch_name(Bus *b, const char *name, NameFn fn, void *user); // now and at every change
const char *bus_owner(const Bus *b, const char *watched);
void bus_own(Bus *b, const char *name); // asked for again after a reconnect
void bus_disown(Bus *b, const char *name);
Bus *bus_session(void);            // the one bus_start made, or NULL

// Objects. A method reads c->in (already checked against `in`) and writes c->out
typedef struct {
    Bus *bus;
    const Msg *msg;
    const char *path;
    Rd in;
    Msg *out;
    void *user;
    const char *error, *error_text;  // set by call_fail
} Call;
void call_fail(Call *c, const char *error, const char *text); // literals; "Failed" stands for org.freedesktop.DBus.Error.Failed
typedef struct { const char *name, *in, *out, *args; void (*fn)(Call *c); } Method; // args: names of all, in then out, "a b c"
typedef struct { const char *name, *sig; void (*get)(Call *c); void (*set)(Call *c); } Prop; // get writes the bare value; set reads it
typedef struct { const char *name, *sig, *args; } SignalInfo;
typedef struct { const char *name; const Method *methods; const Prop *props; const SignalInfo *signals; } Iface; // lists end with a NULL name
void bus_export(Bus *b, const char *path, const Iface *const *ifaces, void *user); // ifaces NULL: withdraw
// Every object under a path: resolve returns its interfaces, or NULL, and may set *user
typedef const Iface *const *(*ResolveFn)(const char *path, void **user);
void bus_export_tree(Bus *b, const char *prefix, ResolveFn fn, void *user);
