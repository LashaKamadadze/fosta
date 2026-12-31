// The network, all of it on worker threads. Blocking calls: never use them on
// the interface thread.
#pragma once
#include "base/base.h"

const char *tr(const char *english); // app/settings.h: errors are worded in the language of the interface
enum { ERR_TEXT = 768 }; // room for the sentence of an error, in alphabets of three bytes a letter too
typedef struct Conn Conn;
// host and port, TLS 1.3 unless plain. err gets a sentence a person can act on.
extern _Thread_local bool net_no_names; // of the last net_connect of this thread
extern _Thread_local bool net_no_such;   // the same: the name service answered that there is no such name
Conn *net_connect(const char *host, int port, bool tls, double timeout, char err[ERR_TEXT]);
ssize_t net_read(Conn *c, void *p, size_t n);  // 0 at the end, -1 on error or timeout
bool net_write(Conn *c, const void *p, size_t n);
void net_set_timeout(Conn *c, double seconds); // how long the other side may be silent; 0: for ever
void net_close(Conn *c);
const char *net_error(Conn *c);
void net_abort(Conn *c); // from another thread: makes a blocked call return

typedef struct { char *scheme, *host, *path; int port; } Url; // path with its query, ready to be sent
bool url_parse(const char *s, Url *u);
void url_free(Url *u);
void url_join(const char *base, const char *ref, Buf *out);
void url_encode(Buf *out, const char *s, const char *keep);
void url_decode(Buf *out, const char *s, size_t n);

typedef struct HttpClient HttpClient; // keeps connections alive; one per thread
typedef struct {
    const char *method, *url;
    const char *const *headers; // "Name: value", NULL-terminated
    const void *body; size_t body_n;
    double timeout;             // seconds without anything arriving or leaving; 0: 30
    size_t max_size;            // of the answer; 0: 64 MB, or no limit for on_data
    int max_redirects;          // 0: none, you get the 3xx itself
    bool (*progress)(size_t done, size_t total, void *user); // false cancels. Of the body sent, or if there is none, received (total 0: unknown)
    // For streams (EventSource): gets the body as it comes, false ends it.
    // Only for a 2xx; any other answer's body goes to HttpRes as usual. First, when the answer has begun, with n = 0
    bool (*on_data)(const void *p, size_t n, void *user);
    void *user;
    bool public_only;           // for addresses out of a letter: never this computer or the network at home, whatever the name says; and nothing goes along by which that host knows us again
} HttpReq;
// no_names: nothing answered that looks up names, or no way leads out, so there is no network; no_such: there is no such
// name (or a cache says so); unsent: no server has the whole of the request, so none can have acted on it
typedef struct { int status; Buf body; Buf headers; char *final_url; bool no_names, no_such, unsent; char err[ERR_TEXT]; } HttpRes;
HttpClient *http_new(void);
void http_free(HttpClient *c);
bool http_stopped(HttpClient *c); // http_abort was called, and no request has heard of it yet
void http_abort(HttpClient *c); // from another thread: the running request fails, or the next one if none is running
void http_awake(HttpClient *c); // from another thread, when the machine has slept: a request it fell asleep over fails now, not after its timeout; nothing else does
// False: no answer, r->err says why. A request that may have reached the server
// is only repeated if that is harmless (not POST or PATCH), so a POST can fail
// here although the server acted on it. Always call http_res_free afterwards.
bool http_do(HttpClient *c, const HttpReq *q, HttpRes *r);
const char *http_header(const HttpRes *r, const char *name); // NULL if absent; first one
void http_res_free(HttpRes *r);

bool http_by_proxy(const char *host); // whether https to this host goes through a proxy: then nothing else asks past it either

// DNS over the system resolver's address (/etc/resolv.conf), for SRV
typedef struct { char target[256]; int port, prio, weight; } Srv;
int dns_srv(const char *name, Srv *out, int max); // how many, in the order to try them; 0: none, no answer, or a proxy is set, past which nobody is asked
