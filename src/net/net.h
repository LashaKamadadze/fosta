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
    u64 over;                   // only over the connection with this number, and never a second time. Else nothing leaves, none is opened, and HttpRes.stranger says so. 0: over any
} HttpReq;
// no_names: nothing answered that looks up names, or no way leads out, so there is no network; no_such: there is no such
// name (or a cache says so); unsent: no server has the whole of the request, so none can have acted on it; over: the number of the connection over which the answer came; closes: the server said with it that it closes the connection now
typedef struct { int status; Buf body; Buf headers; char *final_url; bool no_names, no_such, unsent, stranger, closes; u64 over; char err[ERR_TEXT]; } HttpRes;
HttpClient *http_new(void);
void http_free(HttpClient *c);
bool http_stopped(HttpClient *c); // http_abort was called, and no request has heard of it yet
void http_abort(HttpClient *c); // from another thread: the running request fails, or the next one if none is running
void http_awake(HttpClient *c); // from another thread, when the machine has slept: a request it fell asleep over fails now, not after its timeout; nothing else does
// False: no answer, r->err says why. A request that may have reached the server
// is only repeated if that is harmless (not POST or PATCH), so a POST can fail
// here although the server acted on it. Always call http_res_free afterwards.
// Every connection has a number that no other one ever gets in this run. Who is at the other end of one may be found out over it; over any other there may be somebody else, also over
// one that is opened in silence for a request. By the thread that uses c
bool http_open(HttpClient *c, u64 over); // that one is still open, and nothing runs over it
bool http_do(HttpClient *c, const HttpReq *q, HttpRes *r);
const char *http_header(const HttpRes *r, const char *name); // NULL if absent; first one
void http_res_free(HttpRes *r);

bool http_by_proxy(HttpClient *c, const char *host); // whether https to this host goes through a proxy, or nobody can tell: then nothing else asks past it either. May wait for the desktop's answer, until http_abort
bool http_proxied(const HttpClient *c); // from any thread: the last connection it made, or could not make, went by way of a proxy
// Where the environment names no proxy the desktop is asked, for each new connection: its settings can change, and a script may decide by
// the address. What comes back is malloc'd, one way to a line, the first is tried first: "http://host:port", "direct://". "": there is
// none. HTTP_NOBODY_TO_ASK: none here whose business that is. NULL: no answer; then the last one of this run stands, and without one there is no connection.
// It may take its time, ask_for in http.c at most: it is called on a thread of its own. NULL here: nobody is asked
#define HTTP_NOBODY_TO_ASK "?"
extern char *(*http_ask_desktop)(const char *url);
// The desktop may name other ways now, from any thread. sure: it has said that they changed. Then also whoever only listens looks for the new one;
// every other request comes to its end as it began, and the next one goes the new way
void http_ways_changed(bool sure);
// For so many seconds somebody has waited, and nothing is known; 0: nobody does. The news are told from any thread
double http_unsure(void);
extern void (*http_unsure_news)(void);
void http_without_proxy(void); // the person wants to go without one: in this run, until the desktop answers

// DNS over the system resolver's address (/etc/resolv.conf), for SRV
typedef struct { char target[256]; int port, prio, weight; } Srv;
int dns_srv(HttpClient *c, const char *name, Srv *out, int max); // http_abort(c) ends it; how many, in the order to try them; 0: none, no answer, or a proxy is set, past which nobody is asked
