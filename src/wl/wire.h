// The Wayland wire protocol over its Unix socket. Private to src/wl.
#pragma once
#include "base/base.h"

typedef struct { const u8 *p, *end; int fd; bool bad; } Msg; // one event being read
typedef void (*ObjFn)(u32 id, int op, Msg *m, void *user);

bool wire_connect(void);
void wire_close(void);
bool wire_connected(void);
// A new object that events may come for; fd_event: the one of its events that carries a file descriptor, or -1
u32 wire_new(ObjFn fn, void *user, int fd_event);
void wire_adopt(u32 id, ObjFn fn, void *user); // an object that the compositor made
void wire_dead(u32 id);                        // no more events, please; the number returns with delete_id
// sig: u uint, i int, f fixed (double), s string (may be NULL), o object, n new id, h file descriptor (taken over)
void wire_send(u32 id, int op, const char *sig, ...);
void wire_destroy(u32 *id, int op);            // the destructor request, wire_dead, and *id = 0
void wire_flush(void);
bool wire_wait(double seconds);                // blocks for events; only while starting up

u32 msg_u32(Msg *m);
static inline i32 msg_i32(Msg *m) { return (i32)msg_u32(m); }
// Between two bounds. (Not CLAMP, which would read the message three times.)
static inline i32 msg_range(Msg *m, i32 lo, i32 hi) { i32 v = msg_i32(m); return v < lo ? lo : v > hi ? hi : v; }
static inline float msg_fixed(Msg *m) { return (float)msg_i32(m) / 256; }
const char *msg_str(Msg *m);           // never NULL
const u32 *msg_array(Msg *m, int *n);  // 32-bit elements
