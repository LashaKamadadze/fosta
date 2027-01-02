// A TLS 1.3 client (RFC 8446) over any pair of read and write functions.
#pragma once
#include "crypto/x509.h"

typedef struct {
    ssize_t (*read)(void *user, void *p, size_t n);      // 0 at the end, -1 on error or timeout
    bool (*write)(void *user, const void *p, size_t n);  // all of it, or false
    void *user;
} TlsIo;
typedef struct Tls Tls;

Tls *tls_new(const char *host, int port, TlsIo io); // host in ASCII
void tls_apart(Tls *t); // before the handshake: no ticket from an earlier connection, and none for a later one. By a ticket the other side knows who comes back
bool tls_handshake(Tls *t);
// 1: application data is waiting, 0: the other side ended properly, -1: error or
// timeout. After a timeout (tls_dead is false) reading may go on later.
int tls_fill(Tls *t);
ssize_t tls_read(Tls *t, void *p, size_t n);
bool tls_write(Tls *t, const void *p, size_t n);
bool tls_dead(const Tls *t);
const char *tls_error(const Tls *t); // "" when it was the reading or writing itself that failed
void tls_free(Tls *t, bool say_goodbye); // wipes everything
void tls_forget_tickets(void);
extern _Thread_local const char *tls_fault; // which rule the other side broke last: for the tests, and in the log
