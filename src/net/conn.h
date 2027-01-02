// What the files in src/net share with each other.
#pragma once
#include "net/net.h"
#include "net/tls.h"
#include <stdatomic.h>

// Lets another thread stop whatever waits on it
typedef struct { int fd; atomic_bool on; } Cancel;
void net_cancel_init(Cancel *c);
void net_cancel_fire(Cancel *c);
void net_cancel_reset(Cancel *c);
void net_cancel_free(Cancel *c);
Cancel *http_stop(HttpClient *c); // what http_abort fires, for others that work for the same request

// The connection alone; stop may be NULL. TLS can then be put on top, twice if a proxy speaks it too.
Conn *net_open(const char *host, int port, double timeout, Cancel *stop, char err[ERR_TEXT]);
// The same, but only to addresses of the open internet: not this computer, not the
// network at home. Checked on the very addresses that are connected to, so no name can get around it
Conn *net_open_public(const char *host, int port, double timeout, Cancel *stop, char err[ERR_TEXT]);
void net_apart(Conn *c); // what is said over it from now on has nothing to do with other connections: see tls_apart
bool net_start_tls(Conn *c, const char *host, int port, double timeout, char err[ERR_TEXT]);
extern _Thread_local const char *http_fault; // what exactly was wrong with the last answer that made no sense: for the tests, and in the log
typedef enum { NET_IDLE, NET_DATA, NET_DEAD } NetState;
NetState net_state(Conn *c); // looks without waiting
bool net_timed_out(const Conn *c);

char *url_scheme_host(const Url *u); // "https://host:port", malloc'd: tells origins apart
