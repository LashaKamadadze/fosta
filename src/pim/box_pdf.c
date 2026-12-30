// Foreign PDFs: read and drawn in a box, one for each document; what comes back is checked here. See sys/box.h.
#include "draw/image_box.h"
#include "draw/image_priv.h"
#include "pim/pim.h"
#include "sys/box.h"

Image *image_from_box(const void *bytes, size_t n, ImageGot *got); // sys/box_image.c
void image_to_box(const Image *im, int was_w, int was_h, int rounds, Buf *out);

typedef struct { u32 what; i32 page, width; } Ask;
enum { OPEN = 1, DRAW, WORDS };
enum { MOST_PAGES = 1 << 20, MOST_WORDS = 64 << 20 };

// ── In the box ──────────────────────────────────────────────────
void pdf_box(BoxEnd *e) {
    Buf file = {0}, in = {0}, out = {0};
    Pdf *p = NULL;
    while (box_read(e, &in)) {
        Ask a;
        if (in.n < sizeof a) return;
        memcpy(&a, in.p, sizeof a);
        out.n = 0;
        if (a.what == OPEN && !file.n) {
            buf_add(&file, in.p + sizeof a, in.n - sizeof a); // it is read from here as long as it is open
            p = pdf_open(file.p, file.n);
            i32 pages = p ? pdf_pages(p) : 0;
            buf_add(&out, &pages, sizeof pages);
        } else if (a.what == DRAW) {
            Image *im = p ? pdf_render(p, a.page, a.width) : NULL;
            image_to_box(im, im ? im->w : 0, im ? im->h : 0, -1, &out);
            image_free(im);
        } else if (a.what == WORDS) {
            buf_str(&out, "");
            if (p) pdf_text(p, a.page, &out);
        } else return;
        if (!box_write(e, out.p ? out.p : "", MIN(out.n, (size_t)290 << 20))) return;
    }
}

// ── In the program ──────────────────────────────────────────────
struct PdfForeign { Box *b; const void *p; size_t n; int pages; }; // b NULL: its box has gone; the next page gets a new one
static _Thread_local bool lost;

static bool ask(PdfForeign *f, Ask a, const void *more, size_t n, Buf *out) {
    Buf in = {0};
    buf_add(&in, &a, sizeof a);
    if (n) buf_add(&in, more, n);
    double until = now_s() + 20; // it stops by itself after three seconds of work, but the machine may be busy
    box_allow_cpu(f->b, 8);
    int r = box_send(f->b, in.p, in.n) ? 0 : -1;
    buf_free(&in);
    while (!r && !work_cancelled() && now_s() < until) r = box_receive(f->b, out, .004);
    if (r > 0) return true;
    lost = !work_cancelled();
    box_free(f->b);
    f->b = NULL;
    return false;
}
static bool begin(PdfForeign *f) { // a document that brought its box down on one page can still show the others
    if (f->b) return true;
    f->b = box_take(BOX_PDF);
    if (!f->b) { lost = true; return false; }
    Buf out = {0};
    i32 pages = 0;
    bool ok = ask(f, (Ask){.what = OPEN}, f->p, f->n, &out);
    if (ok && out.n == sizeof pages) memcpy(&pages, out.p, sizeof pages);
    buf_free(&out);
    if (!ok) return false;
    pages = pages > 0 && pages <= MOST_PAGES ? pages : 0;
    if (f->pages && pages != f->pages) pages = 0; // it told something else before
    if (!pages) { box_free(f->b); f->b = NULL; }
    else f->pages = pages;
    return pages > 0;
}
PdfForeign *pdf_foreign_open(const void *p, size_t n) {
    lost = false;
    if (!p || n > 250u << 20 || work_cancelled()) return NULL;
    PdfForeign *f = xcalloc(1, sizeof *f);
    f->p = p, f->n = n;
    if (begin(f)) return f;
    pdf_foreign_close(f);
    return NULL;
}
int pdf_foreign_pages(const PdfForeign *f) { return f ? f->pages : 0; }
Image *pdf_foreign_render(PdfForeign *f, int page, int width) {
    lost = false;
    if (!f || page < 0 || page >= f->pages || width <= 0 || work_cancelled() || !begin(f)) return NULL;
    Buf out = {0};
    Image *im = ask(f, (Ask){DRAW, page, width}, NULL, 0, &out) ? image_from_box(out.p, out.n, NULL) : NULL;
    if (im && (im->w != width || im->frames != 1)) { image_free(im); im = NULL; } // not what was asked for
    buf_free(&out);
    return im;
}
void pdf_foreign_text(PdfForeign *f, int page, Buf *out) {
    lost = false;
    if (!f || page < 0 || page >= f->pages || work_cancelled() || !begin(f)) return;
    Buf got = {0};
    if (ask(f, (Ask){.what = WORDS, .page = page}, NULL, 0, &got))
        for (const char *s = got.p, *end = s + MIN(got.n, (size_t)MOST_WORDS); s < end;) { // UTF-8 as it should be, and no NUL in it
            u32 c = utf8_next(&s, end);
            if (c) buf_utf8(out, c);
        }
    buf_free(&got);
}
void pdf_foreign_close(PdfForeign *f) {
    if (!f) return;
    box_free(f->b);
    free(f);
}
bool pdf_foreign_lost(void) { return lost; }
