// uses: base/base.c draw/image*.c sys/box_image.c draw/inflate.c pim/pdf*.c pim/box_pdf.c crypto/hash.c crypto/aead.c sys/box.c sys/box_lock.c
// Pictures and PDFs through the box: the same to the pixel as without it, and nothing believed that a box says.
#include "draw/image_box.h"
#include "pim/pim.h"
#include "steady.h"
#include "sys/box.h"
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <unistd.h>

Image *image_from_box(const void *bytes, size_t n, ImageGot *got);
void image_to_box(const Image *im, int was_w, int was_h, int rounds, Buf *out);
int image_rounds_of(const u8 *p, size_t n);
static int checks, failed;
#define CHECK(x, ...) do { checks++; if (!(x)) { failed++; printf("%s:%d: %s ", __FILE__, __LINE__, #x); printf(" " __VA_ARGS__); puts(""); } } while (0)

static bool same(const Image *a, const Image *b) {
    if (!a || !b) return a == b;
    int fa = MAX(a->frames, 1), fb = MAX(b->frames, 1);
    if (a->w != b->w || a->h != b->h || fa != fb || a->opaque != b->opaque) return false;
    if (fa > 1 && memcmp(a->delay_ms, b->delay_ms, (size_t)fa * sizeof(int))) return false;
    return !memcmp(a->px, b->px, (size_t)a->w * (size_t)a->h * (size_t)fa * 4);
}
static void folder(const char *dir) {
    DIR *d = opendir(dir);
    CHECK(d != NULL, "%s", dir);
    double plain = 0, boxed = 0;
    int n = 0;
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[600];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        Buf b = {0};
        if (e->d_name[0] == '.' || str_ends(path, ".gz") || str_ends(path, ".py") || !read_file(path, &b)) continue;
        if (str_ends(path, ".pdf")) {
            double t = now_s();
            Pdf *p = pdf_open(b.p, b.n);
            int pages = pdf_pages(p);
            Image *a = p ? pdf_render(p, 0, 700) : NULL;
            Buf w = {0}, v = {0};
            if (p) pdf_text(p, 0, &w);
            plain += now_s() - t;
            t = now_s();
            PdfForeign *f = pdf_foreign_open(b.p, b.n);
            Image *i = pdf_foreign_render(f, 0, 700);
            pdf_foreign_text(f, 0, &v);
            boxed += now_s() - t;
            CHECK(!p == !f && pages == pdf_foreign_pages(f) && same(a, i) && str_eq(w.p ? w.p : "", v.p ? v.p : ""), "%s%s", path, pdf_foreign_lost() ? " (lost)" : "");
            CHECK(!pdf_foreign_render(f, pages, 100) && !pdf_foreign_render(f, -1, 100) && !pdf_foreign_render(f, 0, 0));
            image_free(a), image_free(i), buf_free(&w), buf_free(&v), pdf_close(p), pdf_foreign_close(f);
        } else {
            double t = now_s();
            Image *a = image_decode(b.p, b.n);
            plain += now_s() - t;
            t = now_s();
            ImageGot got;
            Image *i = image_foreign(b.p, b.n, NULL, &got);
            boxed += now_s() - t;
            CHECK(same(a, i) && !got.lost, "%s", path);
            if (a) CHECK(got.w == a->w && got.h == a->h);
            ImageGot less;
            Image *s = image_foreign(b.p, b.n, &(ImageAsk){.most_w = 20, .most_area = 300, .first = true}, &less);
            CHECK(!a == !s && (!s || (s->w <= 20 && s->w * s->h <= 330 && s->frames <= 1 && less.w == a->w)), "%s", path);
            image_free(a), image_free(i), image_free(s);
        }
        n++;
        buf_free(&b);
    }
    if (d) closedir(d);
    printf("%s: %d files, %.0f ms here, %.0f ms through the box\n", dir, n, plain * 1e3, boxed * 1e3);
}
static const char words_[] = "<svg xmlns='http://www.w3.org/2000/svg' width='300' height='60'><rect width='300' height='60' fill='#fff'/>"
                             "<text x='10' y='40' font-size='30' font-family='Helvetica'>Hamburg \xe1\x83\x90\xe1\x83\x91\xe1\x83\x92 \xe6\xbc\xa2</text></svg>";
static void words(void) { // needs fonts: other ones than the box had when it was locked cannot be had
    Image *a = image_decode(words_, sizeof words_ - 1);
    double t = now_s();
    ImageGot got;
    Image *b = image_foreign(words_, sizeof words_ - 1, NULL, &got);
    printf("SVG with words: %.1f ms\n", (now_s() - t) * 1e3);
    int ink = 0;
    for (int i = 0; a && i < a->w * a->h; i++) ink += (a->px[i] & 255) < 128;
    CHECK(ink > 200 && same(a, b), "%s", got.lost ? "lost" : "");
    image_free(a), image_free(b);
}
static void rounds(void) { // how often an animation runs: from pictures that are otherwise too short to be any
    static const struct { const char *file; int n, rounds; } T[] = {
        {"GIF89a\1\0\1\0\0\0\0;", 14, 1}, {"GIF89a\1\0\1\0\0\0\0!\xFF\x0BNETSCAPE2.0\3\1\0\0\0;", 33, -1},
        {"GIF89a\1\0\1\0\0\0\0!\xFF\x0BNETSCAPE2.0\3\1\2\0\0;", 33, 3}, {"GIF89a\1\0\1\0\0\0\0!\xFF\x0BNETSCAPE2.0\3\1\2", 30, 1},
        {"RIFF\0\0\0\0WEBPANIM\6\0\0\0\0\0\0\0\4\0", 26, 4}, {"RIFF\0\0\0\0WEBPANIM\6\0\0\0\0\0\0\0\0\0", 26, -1}, {"RIFF\0\0\0\0WEBPANIM\6\0\0\0\0", 21, -1}};
    for (int i = 0; i < COUNT(T); i++) CHECK(image_rounds_of((const u8 *)T[i].file, (size_t)T[i].n) == T[i].rounds, "%d", i);
}
static u32 seed = 7;
static u32 rnd(u32 n) { seed = seed * 1664525 + 1013904223; return (seed >> 7) % n; }
static void lies(void) { // an answer changed in any way: a sound picture or none
    Image *im = image_new(5, 4);
    im->px = xrealloc(im->px, 5 * 4 * 4 * 3);
    memset(im->px, 0x7F, 5 * 4 * 4 * 3);
    im->frames = 3;
    im->delay_ms = xcalloc(3, sizeof(int));
    im->delay_ms[1] = 40;
    Buf good = {0}, bad = {0};
    image_to_box(im, 50, 40, 2, &good);
    ImageGot got;
    Image *back = image_from_box(good.p, good.n, &got);
    CHECK(same(im, back) && got.w == 50 && got.h == 40 && got.rounds == 2);
    image_free(back);
    im->opaque = true; // it is not
    bad.n = 0;
    image_to_box(im, 5, 4, -1, &bad);
    back = image_from_box(bad.p, bad.n, &got);
    CHECK(back && !back->opaque && got.rounds == -1);
    image_free(back);
    static const u32 odd[] = {0, 1, 2, 4, 5, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0x10000, 0x4000000, 3, 60};
    int taken = 0;
    for (int i = 0; i < 300000; i++) {
        bad.n = 0;
        buf_add(&bad, good.p, good.n);
        for (u32 k = 1 + rnd(3); k--;) { u32 v = rnd(3) ? odd[rnd(COUNT(odd))] : rnd(1u << 24); memcpy(bad.p + 4 * rnd(11), &v, 4); }
        size_t n = rnd(4) ? bad.n : rnd((u32)bad.n + 1);
        void *tight = xmalloc(MAX(n, (size_t)1)); // so that one byte too far is seen
        memcpy(tight, bad.p, n);
        back = image_from_box(tight, n, &got);
        free(tight);
        if (!back) continue;
        taken++;
        u32 all = 0;
        for (i64 p = 0; p < (i64)back->w * back->h * back->frames; p++) all ^= back->px[p];
        static volatile u32 seen; // or the reading would be left out
        seen = all, (void)seen;
        for (int f = 0; back->frames > 1 && f < back->frames; f++) if (back->delay_ms[f] < 0) CHECK(!"delay");
        image_free(back);
    }
    CHECK(taken > 1000);
    image_free(im), buf_free(&good), buf_free(&bad);
}
static void *stops(void *flag) { usleep(20000); __atomic_store_n((bool *)flag, true, __ATOMIC_RELAXED); return NULL; }
static void ends(void) {
    Buf b = {0}; // a picture that takes long
    buf_str(&b, "<svg xmlns='http://www.w3.org/2000/svg' width='3000' height='3000'>");
    for (int i = 0; i < 20000; i++) buf_fmt(&b, "<circle cx='%d' cy='1500' r='1400' fill='#%06x' opacity='.5'/>", i % 3000, i * 77);
    buf_str(&b, "</svg>");
    bool flag = false;
    pthread_t t;
    pthread_create(&t, NULL, stops, &flag);
    ImageGot got;
    double from = calm_s();
    Image *im = image_foreign(b.p, b.n, &(ImageAsk){.stop = &flag}, &got);
    from = calm_s() - from;
    pthread_join(t, NULL);
    CHECK(!im && !got.lost && from < 2, "%.0f ms", from * 1e3);
    CHECK(!image_foreign(b.p, b.n, &(ImageAsk){.stop = &flag}, &got) && !got.lost);
    im = image_foreign(b.p, b.n, NULL, &got);
    CHECK(got.cpu > .1 && got.cpu < 6 && !got.lost, "%.1f s", got.cpu);
    image_free(im);
    buf_free(&b);
    CHECK(!image_foreign("no picture at all", 17, NULL, &got) && !got.lost && !got.w);
    // A PDF whose box is killed: this page is lost, the next call gets a new one
    if (!read_file("tests/media/cairo.pdf", &b)) { CHECK(!"file"); return; }
    PdfForeign *f = pdf_foreign_open(b.p, b.n);
    Image *one = pdf_foreign_render(f, 0, 300);
    char cmd[80];
    snprintf(cmd, sizeof cmd, "pkill -KILL -P %d fosta-box", (int)getpid()); // our own children only
    CHECK(system(cmd) == 0);
    im = pdf_foreign_render(f, 0, 300);
    CHECK(one && !im && pdf_foreign_lost());
    im = pdf_foreign_render(f, 0, 300);
    CHECK(im && same(one, im) && !pdf_foreign_lost());
    image_free(im), image_free(one);
    flag = true;
    image_cancel(&flag);
    CHECK(!pdf_foreign_render(f, 0, 300) && !pdf_foreign_lost() && !pdf_foreign_open(b.p, b.n) && !pdf_foreign_lost());
    image_cancel(NULL);
    pdf_foreign_close(f);
    buf_free(&b);
}
int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    if (argc > 1) { for (int i = 1; i < argc; i++) folder(argv[i]); return failed != 0; }
    folder("tests/media");
    words();
    rounds();
    lies();
    ends();
    BoxHolds h = box_holds();
    CHECK(h.known && h.pictures && h.pdf && !h.letters);
    printf("%d checks, %d failed\n", checks, failed);
    return failed != 0;
}
