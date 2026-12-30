// The server alone, on a real socket and by the real clock, so that it can be asked the same as the others (compare.py)
#include "jmap.h"
#include "real.h"
#include <netinet/in.h>
void wire_ev(const Ev *e);
int serve_port(int port);
int serve_port(int port) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((u16)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int l = __real_socket(AF_INET, SOCK_STREAM, 0), on = 1, fds[64] = {0};
    __real_setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 20)) die("cannot listen on %d", port);
    for (;;) {
        struct pollfd p[65] = {{l, POLLIN, 0}};
        for (int i = 0; i < 64; i++) p[i + 1] = (struct pollfd){fds[i] ? fds[i] : -1, POLLIN, 0};
        __real_poll(p, 65, 1);
        struct timespec t;
        __real_clock_gettime(CLOCK_REALTIME, &t);
        W->wall = 0, W->now = t.tv_sec * SECOND + t.tv_nsec;
        if (p[0].revents) for (int i = 0, c = accept(l, NULL, NULL); c >= 0 && i < 64; i++) if (!fds[i]) {
            fds[i] = c;
            for (int k = 0; k < W->wires.n; k++) if (W->wires.v[k]->id == i + 1) { Wire *w = W->wires.v[k]; bytes_free(&w->up), bytes_free(&w->down); *w = (Wire){.id = i + 1, .open = true}; c = -1; }
            if (c >= 0) { Wire *w = w_alloc(sizeof *w); *w = (Wire){.id = i + 1, .open = true}; w_push(&W->wires, w); }
            break;
        }
        for (int i = 0; i < 64; i++) {
            if (!fds[i]) continue;
            Wire *w = wire_of(i + 1);
            char b[65536];
            ssize_t r = p[i + 1].revents ? __real_recv(fds[i], b, sizeof b, 0) : -2;
            if (r > 0) bytes_add(&w->up, b, (size_t)r), server_bytes(w);
            if (r == 0 || r == -1) { w->told = true; server_gone(w); __real_close(fds[i]); fds[i] = 0; }
        }
        due_run();
        for (int i = 0; i < 64; i++) {
            Wire *w = fds[i] ? wire_of(i + 1) : NULL;
            if (!w || w->there <= w->took) continue;
            ssize_t r = __real_send(fds[i], w->down.p + w->took, w->there - w->took, MSG_NOSIGNAL);
            if (r > 0) w->took += (size_t)r;
        }
    }
}
