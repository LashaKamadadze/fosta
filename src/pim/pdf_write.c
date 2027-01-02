// PDF: writing pages that are pictures. Pages of text keep every pixel, in few
// colours; photographs become JPEG where that is much smaller.
#include "pim/pdf_priv.h"
#include <math.h>

typedef struct { Buf data; const char *filter; char space[40]; char table[1800]; int bits, colors; } Packed;

static u32 on_white(u32 c) { // no alpha on paper
    u32 w = 255 - (c >> 24);
    return ((c >> 16 & 255) + w) << 16 | ((c >> 8 & 255) + w) << 8 | ((c & 255) + w);
}
static int palette(const Image *im, u32 pal[256]) { // how many colours, or 257 for too many
    int slot[1024], n = 0;
    memset(slot, -1, sizeof slot);
    u32 last = 0xFF000000u;
    for (size_t i = 0; i < (size_t)im->w * (size_t)im->h; i++) {
        u32 c = on_white(im->px[i]);
        if (c == last) continue;
        last = c;
        u32 h = c * 2654435761u >> 22;
        while (slot[h] >= 0 && pal[slot[h]] != c) h = (h + 1) & 1023;
        if (slot[h] >= 0) continue;
        if (n == 256) return 257;
        slot[h] = n;
        pal[n++] = c;
    }
    return n;
}
static int by_value(const void *a, const void *b) { u32 x = *(const u32 *)a, y = *(const u32 *)b; return x < y ? -1 : x > y; }
static void pack(const Image *im, Packed *o) {
    u32 pal[256] = {0};
    int n = palette(im, pal), w = im->w, h = im->h;
    bool gray = n <= 256;
    for (int i = 0; i < n && gray; i++) gray = (pal[i] & 255) == (pal[i] >> 8 & 255) && (pal[i] & 255) == pal[i] >> 16;
    Buf raw = {0};
    o->filter = "/FlateDecode";
    o->bits = 8;
    o->colors = 1;
    if (n <= 256) {
        qsort(pal, (size_t)n, sizeof *pal, by_value); // near values near each other pack better
        if (n <= 16) o->bits = n <= 2 ? 1 : n <= 4 ? 2 : 4;
        if (gray && o->bits == 8) snprintf(o->space, sizeof o->space, "/DeviceGray");
        else {
            size_t at = 0;
            for (int i = 0; i < n; i++) at += (size_t)snprintf(o->table + at, sizeof o->table - at, "%06X", pal[i]);
        }
        size_t stride = ((size_t)w * (size_t)o->bits + 7) / 8;
        u8 *row = xmalloc(stride + 1);
        for (int y = 0; y < h; y++) {
            memset(row, 0, stride + 1);
            u32 last = 0xFF000000u;
            int k = 0;
            for (int x = 0; x < w; x++) {
                u32 c = on_white(im->px[(size_t)y * (size_t)w + (size_t)x]);
                if (c != last) k = gray && o->bits == 8 ? (int)(c & 255) : (int)((u32 *)bsearch(&c, pal, (size_t)n, sizeof c, by_value) - pal);
                last = c;
                row[1 + (size_t)x * (size_t)o->bits / 8] |= (u8)(k << (8 - o->bits - x * o->bits % 8));
            }
            buf_add(&raw, row, stride + 1);
        }
        free(row);
        zlib_deflate((u8 *)raw.p, raw.n, &o->data);
        buf_free(&raw);
        return;
    }
    snprintf(o->space, sizeof o->space, "/DeviceRGB");
    o->colors = 3;
    u8 *row = xmalloc(3 * (size_t)w + 1);
    for (int y = 0; y < h; y++) { // each row as the difference from the one above
        row[0] = y ? 2 : 0;
        for (int x = 0; x < w; x++) {
            size_t at = (size_t)y * (size_t)w + (size_t)x;
            u32 c = on_white(im->px[at]), up = y ? on_white(im->px[at - (size_t)w]) : 0;
            for (int k = 0; k < 3; k++) row[1 + 3 * x + k] = (u8)((c >> (16 - 8 * k)) - (up >> (16 - 8 * k)));
        }
        buf_add(&raw, row, 3 * (size_t)w + 1);
    }
    free(row);
    zlib_deflate((u8 *)raw.p, raw.n, &o->data);
    buf_free(&raw);
    Buf jpeg = {0};
    jpeg_encode(im->px, w, h, w, 94, &jpeg);
    if (jpeg.n && jpeg.n < o->data.n * 2 / 5) { buf_free(&o->data); o->data = jpeg; o->filter = "/DCTDecode"; }
    else buf_free(&jpeg);
}
static void paper(const Image *im, double *w, double *h) { // the size whose shape it has; points
    static const double sizes[][2] = {{595.276, 841.89}, {612, 792}, {612, 1008}, {419.528, 595.276}, {841.89, 1190.551}};
    double ratio = (double)im->h / im->w;
    for (int i = 0; i < COUNT(sizes); i++) for (int turn = 0; turn < 2; turn++) {
        *w = sizes[i][turn];
        *h = sizes[i][!turn];
        if (fabs(*h / *w / ratio - 1) < .006) return;
    }
    *w = ratio < 1 ? 841.89 : 595.276;
    *h = *w * ratio;
}
bool pdf_write_pages(PagePicture page, void *user, int n, Buf *out) {
    if (n < 1) return false;
    size_t base = out->n, *at = xcalloc((size_t)n * 3 + 4, sizeof *at);
    buf_str(out, "%PDF-1.5\n%\xE2\xE3\xCF\xD3\n");
    #define OBJ(k) (at[k] = out->n - base, buf_fmt(out, "%d 0 obj\n", (k)))
    OBJ(1);
    buf_str(out, "<</Type/Catalog/Pages 2 0 R>>\nendobj\n");
    OBJ(2);
    buf_fmt(out, "<</Type/Pages/Count %d/Kids[", n);
    for (int i = 0; i < n; i++) buf_fmt(out, "%d 0 R ", 3 + 3 * i);
    buf_str(out, "]>>\nendobj\n");
    for (int i = 0; i < n; i++) {
        Image *im = page(user, i);
        if (!im || im->w < 1 || im->h < 1) { if (im) image_free(im); free(at); out->n = base; return false; }
        double w, h;
        char draw[96];
        Packed p = {0};
        paper(im, &w, &h);
        pack(im, &p);
        int k = 3 + 3 * i, len = snprintf(draw, sizeof draw, "%.3f 0 0 %.3f 0 0 cm /P Do", w, h);
        OBJ(k);
        buf_fmt(out, "<</Type/Page/Parent 2 0 R/MediaBox[0 0 %.3f %.3f]/Resources<</XObject<</P %d 0 R>>>>/Contents %d 0 R>>\nendobj\n", w, h, k + 2, k + 1);
        OBJ(k + 1);
        buf_fmt(out, "<</Length %d>>\nstream\n%s\nendstream\nendobj\n", len, draw);
        OBJ(k + 2);
        buf_fmt(out, "<</Type/XObject/Subtype/Image/Width %d/Height %d/BitsPerComponent %d/ColorSpace", im->w, im->h, p.bits);
        if (p.table[0]) buf_fmt(out, "[/Indexed/DeviceRGB %d<%s>]", (int)strlen(p.table) / 6 - 1, p.table);
        else buf_str(out, p.space);
        if (!strcmp(p.filter, "/FlateDecode")) buf_fmt(out, "/DecodeParms<</Predictor 15/Colors %d/BitsPerComponent %d/Columns %d>>", p.colors, p.bits, im->w);
        buf_fmt(out, "/Filter%s/Length %zu>>\nstream\n", p.filter, p.data.n);
        buf_add(out, p.data.p, p.data.n);
        buf_str(out, "\nendstream\nendobj\n");
        buf_free(&p.data);
        image_free(im);
    }
    #undef OBJ
    size_t table = out->n - base;
    buf_fmt(out, "xref\n0 %d\n0000000000 65535 f \n", 3 + 3 * n);
    for (int i = 1; i < 3 + 3 * n; i++) buf_fmt(out, "%010zu 00000 n \n", at[i]);
    buf_fmt(out, "trailer\n<</Size %d/Root 1 0 R>>\nstartxref\n%zu\n%%%%EOF\n", 3 + 3 * n, table);
    free(at);
    return true;
}
