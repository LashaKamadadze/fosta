// Between the two sides of the box (doc_box.c, doc_serve.c), and for tests that keep both in one process or forge answers.
#pragma once
#include "base/base.h"

typedef struct { // how the program reaches a box: sys/box.h, unless a test says otherwise
    void *(*open)(void);
    bool (*send)(void *box, const void *head, size_t hn, const void *p, size_t n); // one message out of two parts; false: it was gone before
    int (*receive)(void *box, Buf *out, double seconds);
    void (*close)(void *box);
    void (*watch)(void *box, void (*fn)(void *user), void *user); // fn NULL: no more
    void (*allow)(void *box, double seconds);
    bool (*job)(bool clean, const char *html, size_t n, double seconds, Buf *out); // box_do_html_clean or box_do_html_text
    int (*timer)(double seconds, void (*fn)(void *user), void *user); // in the loop; NULL: there is none
    void (*cancel)(int timer);
} BoxCalls;
void doc_box_test(const BoxCalls *calls); // for tests alone, before the first letter; NULL: the real one again. tests/box_here.h has both sides in one process
void doc_box_patient(bool on); // for tests alone: every call waits for its answer to the end, instead of saying "not yet"
bool box_answer_ask(const void *p, size_t n, Buf *out); // while `send` runs: the program's answer when the other side asks for a picture

typedef struct Serve Serve;               // the side that reads letters
typedef struct {
    bool (*read)(void *end, Buf *out);    // the next message; false: there is nobody any more
    bool (*write)(void *end, const void *p, size_t n);
    void *end;
} ServeEnd;
Serve *serve_new(const ServeEnd *end);
bool serve_message(Serve *s, const void *p, size_t n); // false: it is over
void serve_free(Serve *s);
