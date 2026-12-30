// For tests that link the toolkit without src/sys: the box is not there, so what would be read in it is read here.
// box_dead makes it fail, as when it died.
#pragma once
#include "sys/box.h"
#include "ui/edit_int.h"
#include <sys/wait.h>
#include <unistd.h>
#ifdef __SANITIZE_ADDRESS__
#include <sanitizer/lsan_interface.h>
#else
#define __lsan_disable() ((void)0)
#define __lsan_enable() ((void)0)
#endif

static bool box_dead;
static volatile bool box_apart; // in a process of its own, as in life: for tests that go on while the box is at it
static volatile bool box_blind; // no answer about a picture
static volatile bool box_hangs; // it goes on when that is over, or ends when nobody wants it any more
__attribute__((constructor)) static void box_unhurried(void) { html_patience = 60; } // reads in this process, not beside it
static int box_jobs;
bool box_job(BoxJob job, const void *p, size_t n, const bool *stop, double seconds, Buf *out, double *cpu) {
    (void)seconds;
    if (cpu) *cpu = 0;
    while (box_hangs && !(stop && __atomic_load_n(stop, __ATOMIC_RELAXED))) usleep(1000);
    if (box_dead || (stop && __atomic_load_n(stop, __ATOMIC_RELAXED))) return false;
    if (box_blind && job != JOB_PASTE) return false;
    box_jobs++;
    image_cancel(stop);
    int way[2];
    if (job == JOB_PASTE && box_apart && !pipe(way)) {
        pid_t pid = fork();
        if (!pid) {
            Buf b = {0};
            box_do_paste(p, n, &b);
            for (size_t at = 0; at < b.n;) { ssize_t k = write(way[1], b.p + at, b.n - at); if (k <= 0) break; at += (size_t)k; }
            _exit(0);
        }
        close(way[1]);
        char part[4096];
        for (ssize_t k; (k = read(way[0], part, sizeof part)) > 0;) buf_add(out, part, (size_t)k);
        close(way[0]);
        waitpid(pid, NULL, 0);
    } else if (job == JOB_PASTE) box_do_paste(p, n, out);
    if ((job == JOB_IMAGE || job == JOB_SVG) && box_do_image) {
        __lsan_disable(); // in a box nothing is given back: the process ends
        Buf b = {0};
        box_do_image(p, n, &b);
        __lsan_enable();
        buf_add(out, b.p, b.n);
        buf_free(&b);
    }
    image_cancel(NULL);
    return out->n > 0;
}
