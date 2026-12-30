// Letters with both sides of the box in this process: the same bytes, the same checks, no walls. For tests that look at what
// is said, forge answers, or run under a debugger; the program itself has no such way (src/html/serve.h).
//   doc_box_test(&box_here);
#pragma once
#include "html/serve.h"
#include "sys/box.h"

typedef struct { Serve *s; Buf reply; bool has; Vec(Buf) back; int at; bool dead; } Here;
static void (*here_forge)(Buf *m);  // may change every message that comes back
static int here_late;               // so many looks go by before an answer is there
static int here_open_boxes, here_said;
static bool here_read(void *end, Buf *out) {
    Here *h = end;
    if (!h->has) return false;
    buf_add(out, h->reply.p, h->reply.n);
    h->has = false, h->reply.n = 0;
    return true;
}
static bool here_write(void *end, const void *p, size_t n) {
    Here *h = end;
    Buf m = {0};
    buf_add(&m, p, n);
    here_said++;
    if (here_forge) here_forge(&m);
    if (n && *(const u8 *)p == 0) { // it asks for a picture and waits
        h->reply.n = 0;
        h->has = box_answer_ask(m.p, m.n, &h->reply);
        buf_free(&m);
        return h->has;
    }
    vec_push(&h->back, m);
    return true;
}
static void *here_open(void) {
    Here *h = xcalloc(1, sizeof *h);
    h->s = serve_new(&(ServeEnd){here_read, here_write, h});
    here_open_boxes++;
    return h;
}
static bool here_send(void *box, const void *head, size_t hn, const void *p, size_t n) {
    Here *h = box;
    if (h->dead) return false;
    Buf m = {0};
    buf_add(&m, head, hn);
    if (n) buf_add(&m, p, n);
    h->dead = !serve_message(h->s, m.p, m.n);
    buf_free(&m);
    return true; // whoever dies of it has got it: that shows when the answer is taken
}
static int here_receive(void *box, Buf *out, double seconds) {
    Here *h = box;
    static int looks;
    if (here_late && seconds < 1 && ++looks % here_late) return 0;
    if (h->at >= h->back.n) return h->dead || seconds > 1 ? -1 : 0;
    Buf *m = &h->back.v[h->at++];
    buf_add(out, m->p ? m->p : "", m->n);
    buf_free(m);
    if (h->at == h->back.n) h->at = h->back.n = 0;
    return 1;
}
static void here_close(void *box) {
    Here *h = box;
    serve_free(h->s);
    for (int i = h->at; i < h->back.n; i++) buf_free(&h->back.v[i]);
    vec_free(&h->back);
    buf_free(&h->reply);
    free(h);
    here_open_boxes--;
}
static bool here_job(bool clean, const char *html, size_t n, double seconds, Buf *out) {
    (void)seconds;
    if (clean) box_do_html_clean((const u8 *)html, n, out); else box_do_html_text((const u8 *)html, n, out);
    if (here_forge) here_forge(out);
    return out->n > 0;
}
static const BoxCalls box_here __attribute__((unused)) = {.job = here_job, .open = here_open, .send = here_send, .receive = here_receive, .close = here_close};
