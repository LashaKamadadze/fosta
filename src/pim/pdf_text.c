// PDF: the text of a page, in the order one reads it. Characters become pieces of
// lines; the pieces are sorted by cutting the page along its white gaps.
#include "pim/pdf_priv.h"
#include <math.h>

typedef struct { float x0, x1, y, size; int at, n; } Piece; // y: the baseline; text at `at` in the buffer of pieces
typedef struct { Vec(Piece) v; Buf text; } Pieces;
typedef struct { const Pieces *all; Buf *out; float last_y, last_size; bool any; } Writer;

static void gather(const TextOut *t, Pieces *o, double ax, double ay) { // everything written along the direction ax, ay
    Piece *p = NULL;
    float end = 0;
    for (int i = 0; i < t->v.n; i++) {
        const TextBit *b = &t->v.v[i];
        double len = hypot(b->dx, b->dy);
        if (!(len > 0) || !(b->size > 0) || (b->dx * ax + b->dy * ay) / len < .97) continue;
        float x = (float)(b->x * ax + b->y * ay), y = (float)(b->y * ax - b->x * ay), x1 = (float)(b->x1 * ax + b->y1 * ay), size = b->size;
        if (!isfinite(x) || !isfinite(y) || !isfinite(x1)) continue;
        bool same = p && fabsf(y - p->y) < .5f * MAX(size, p->size) && x > end - .7f * size && x < end + 1.5f * size && size < 2.6f * p->size && p->size < 2.6f * size;
        if (b->space) { if (same) end = MAX(end, x); continue; } // where it stands says it better
        if (same && x < end - .4f * size && p->n >= b->n && !memcmp(o->text.p + p->at + p->n - b->n, t->text.p + b->at, (size_t)b->n)) continue; // the same letter twice: a poor man's bold
        if (!same) {
            vec_push(&o->v, ((Piece){.x0 = x, .x1 = x, .y = y, .size = size, .at = (int)o->text.n}));
            p = &o->v.v[o->v.n - 1];
        } else if (x > end + .17f * size || (i && t->v.v[i - 1].space && x > p->x1 + .08f * size)) { buf_ch(&o->text, ' '); p->n++; }
        buf_add(&o->text, t->text.p + b->at, (size_t)b->n);
        p->n += b->n;
        p->x1 = MAX(p->x1, x1);
        end = x1;
        if (size > p->size) p->size = size, p->y = y;
    }
}
static int by_y(const void *a, const void *b) { const Piece *p = a, *q = b; return p->y < q->y ? -1 : p->y > q->y; }
static int by_x(const void *a, const void *b) { const Piece *p = a, *q = b; return p->x0 < q->x0 ? -1 : p->x0 > q->x0; }

// Letters stand in the order they are seen. Hebrew and Arabic are read the other way.
static int side(u32 c) { // 1 right to left, -1 left to right, 0 neither, -2 figures
    if ((c >= 0x590 && c < 0x8FF && !(c >= 0x660 && c < 0x66A) && !(c >= 0x6F0 && c < 0x6FA)) || (c >= 0xFB1D && c < 0xFE00) || (c >= 0xFE70 && c < 0xFEFF)) return 1;
    return (c >= '0' && c <= '9') || (c >= 0x660 && c < 0x6FA) ? -2 : cp_is_word(c) ? -1 : 0;
}
static void flip(u32 *v, int n) { for (int i = 0; i < n / 2; i++) { u32 t = v[i]; v[i] = v[n - 1 - i]; v[n - 1 - i] = t; } }
static void write_line(Buf *out, const Buf *line) {
    int n = 0, right = 0, left = 0;
    const char *s = line->p, *end = line->p + line->n;
    u32 *v = xmalloc((line->n + 1) * sizeof *v);
    while (s < end) { u32 c = v[n++] = utf8_next(&s, end); int d = side(c); right += d == 1; left += d == -1; }
    if (!right) { buf_add(out, line->p, line->n); free(v); return; }
    bool turned = right >= left; // the line as a whole runs to the left
    if (turned) flip(v, n);
    for (int i = 0; i < n;) { // turn back what runs the other way
        int d = side(v[i]), last = i;
        if (turned ? d >= 0 : d != 1) { i++; continue; }
        for (int k = i; k < n; k++) {
            int q = side(v[k]);
            if (turned ? q == 1 : q < 0) break;
            if (q) last = k;
        }
        flip(v + i, last - i + 1);
        i = last + 1;
    }
    for (int i = 0; i < n; i++) {
        static const char pairs[] = "()[]{}<>";
        const char *q = turned && v[i] < 128 && v[i] ? strchr(pairs, (int)v[i]) : NULL; // brackets were mirrored
        buf_utf8(out, q ? (u32)pairs[(q - pairs) ^ 1] : v[i]);
    }
    free(v);
}
static void write_rows(Writer *w, Piece *p, int n) { // sorted by y
    for (int i = 0; i < n;) {
        int e = i + 1;
        while (e < n && p[e].y - p[i].y < .45f * MIN(p[e].size, p[i].size)) e++;
        qsort(p + i, (size_t)(e - i), sizeof *p, by_x);
        if (w->any && fabsf(p[i].y - w->last_y) > 1.75f * MAX(p[i].size, w->last_size)) buf_ch(w->out, '\n');
        Buf line = {0};
        for (int k = i; k < e; k++) {
            if (k > i) buf_str(&line, p[k].x0 - p[k - 1].x1 > .6f * p[k].size ? "  " : p[k].x0 - p[k - 1].x1 > .12f * p[k].size ? " " : "");
            buf_add(&line, w->all->text.p + p[k].at, (size_t)p[k].n);
        }
        write_line(w->out, &line);
        buf_free(&line);
        buf_ch(w->out, '\n');
        w->last_y = p[i].y;
        w->last_size = p[i].size;
        w->any = true;
        i = e;
    }
}
// A gap from top to bottom with running text on both sides? Tables have such gaps too, but their cells are short.
static bool column_gap(Piece *p, int n, float *cut) {
    qsort(p, (size_t)n, sizeof *p, by_x);
    float right = p[0].x1, best = 0, size = 0, low = 1e30f, high = -1e30f;
    for (int i = 0; i < n; i++) size += p[i].size / (float)n;
    for (int i = 1; i < n; i++) {
        if (p[i].x0 - right > best) { best = p[i].x0 - right; *cut = right + best / 2; }
        right = MAX(right, p[i].x1);
    }
    if (best < .9f * size) return false;
    for (int side = 0; side < 2; side++) {
        float x0 = 1e30f, x1 = -1e30f, sum = 0;
        int count = 0;
        low = 1e30f;
        high = -1e30f;
        for (int i = 0; i < n; i++) {
            if ((p[i].x0 > *cut) != side) continue;
            x0 = MIN(x0, p[i].x0); x1 = MAX(x1, p[i].x1); low = MIN(low, p[i].y); high = MAX(high, p[i].y);
            sum += p[i].x1 - p[i].x0;
            count++;
        }
        if (count < 4 || x1 - x0 < 11 * size || sum / (float)count < .55f * (x1 - x0) || high - low < 3 * size) return false;
    }
    return true;
}
static void write_area(Writer *w, Piece *p, int n, int depth) {
    if (!work(200 * (i64)n)) return;
    float cut = 0;
    if (n > 7 && depth < 40 && column_gap(p, n, &cut)) {
        int left = 0;
        while (left < n && p[left].x0 <= cut) left++;
        write_area(w, p, left, depth + 1);
        w->last_y = -1e30f; // a new column starts a new paragraph
        write_area(w, p + left, n - left, depth + 1);
        return;
    }
    qsort(p, (size_t)n, sizeof *p, by_y);
    if (n > 7 && depth < 40) { // the widest gap across: a heading over two columns ends there
        float best = 0, size = 0;
        int at = 0;
        for (int i = 0; i < n; i++) size += p[i].size / (float)n;
        for (int i = 1; i < n; i++) { float gap = p[i].y - p[i].size - p[i - 1].y; if (gap > best) best = gap, at = i; }
        if (at && best > .35f * size) {
            write_area(w, p, at, depth + 1);
            write_area(w, p + at, n - at, depth + 1);
            return;
        }
    }
    write_rows(w, p, n);
}
static void text_of_page(Pdf *p, int page, Buf *out) {
    if (!p || page < 0 || page >= p->pages.n) return;
    const PdfPage *g = &p->pages.v[page];
    double w = g->box[2] - g->box[0], h = g->box[3] - g->box[1];
    TextOut t = {0};
    pdf_draw_page(p, g, NULL, g->rotate & 1 ? pdf_page_matrix(g, h, w) : pdf_page_matrix(g, w, h), &t);
    Writer k = {.out = out};
    static const double DIR[4][2] = {{1, 0}, {0, -1}, {0, 1}, {-1, 0}}; // upright first, then what is written up, down, upside down
    for (int i = 0; i < 4 && t.text.n; i++) {
        Pieces all = {0};
        gather(&t, &all, DIR[i][0], DIR[i][1]);
        k.all = &all;
        k.last_y = -1e30f;
        if (all.v.n) write_area(&k, all.v.v, all.v.n, 0);
        vec_free(&all.v);
        buf_free(&all.text);
    }
    vec_free(&t.v);
    buf_free(&t.text);
}
void pdf_text(Pdf *p, int page, Buf *out) {
    image_work_begin(1500000000);
    image_work_fix(0);
    text_of_page(p, page, out);
    if (p && !work(1)) pdf_fonts_free(p);
    image_work_end();
}
