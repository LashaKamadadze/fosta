// uses: base/base.c pim/pdf*.c draw/image*.c draw/inflate.c draw/webp.c draw/svg.c crypto/hash.c crypto/aead.c
// PDFs against poppler's rendering of the same files (tests/media/make.py), text, damage, and our own files.
#include "pim/pim.h"
#include "crypto/crypto.h"
#include "steady.h"
#include <math.h>
#include <sys/wait.h>
#include <unistd.h>

static int bad;
#define CHECK(ok, ...) do { if (!(ok)) { bad++; printf("  "); printf(__VA_ARGS__); printf("  (%s:%d)\n", __FILE__, __LINE__); } } while (0)
static u32 next(void) { static u32 s = 12345; s ^= s << 13; s ^= s >> 17; return s ^= s << 5; }

static Pdf *load(const char *name, Buf *b) {
    char p[300];
    snprintf(p, sizeof p, "tests/media/%s.pdf", name);
    *b = (Buf){0};
    CHECK(read_file(p, b), "cannot read %s; run from the project's directory", p);
    return pdf_open(b->p, b->n);
}
static double difference(const Image *a, const Image *b) { // of both made four times smaller: fonts are smoothed differently
    if (a->w != b->w || a->h != b->h) return 999;
    int w = MAX(1, a->w / 4), h = MAX(1, a->h / 4);
    Image *x = image_scale(a, w, h), *y = image_scale(b, w, h);
    double sum = 0;
    for (int i = 0; i < w * h; i++) for (int k = 0; k < 24; k += 8) sum += abs((int)(x->px[i] >> k & 255) - (int)(y->px[i] >> k & 255));
    image_free(x);
    image_free(y);
    return sum / (w * h * 3);
}
static Image *reference(const char *name) {
    char p[300];
    snprintf(p, sizeof p, "tests/media/%s.pdf.ref.gz", name);
    Buf z = {0}, b = {0};
    Image *im = NULL;
    u32 h[3];
    if (read_file(p, &z) && gzip_inflate((u8 *)z.p, z.n, &b, 64 << 20) && b.n > 12) {
        memcpy(h, b.p, 12);
        im = image_new((int)h[0], (int)h[1]);
        if (im && b.n >= 12 + (size_t)h[0] * h[1] * 4) memcpy(im->px, b.p + 12, (size_t)h[0] * h[1] * 4);
    }
    buf_free(&z);
    buf_free(&b);
    return im;
}
static void rendering(void) {
    static const char *const names[][2] = {{"cairo", "cairo"}, {"images", "images"}, {"fax", "fax"}, {"rc4", "cairo"}, {"aes128", "cairo"}, {"aes256", "cairo"}, {"broken", "cairo"}};
    for (int i = 0; i < COUNT(names); i++) {
        Buf b;
        Pdf *p = load(names[i][0], &b);
        CHECK(p && pdf_pages(p) == 1, "%s: opens", names[i][0]);
        Image *ref = reference(names[i][1]), *im = ref ? pdf_render(p, 0, ref->w) : NULL;
        CHECK(im && ref && difference(im, ref) < 2.5, "%s: differs by %.2f", names[i][0], im && ref ? difference(im, ref) : -1);
        CHECK(!pdf_render(p, 1, 100) && !pdf_render(p, -1, 100) && !pdf_render(p, 0, 0), "pages and sizes that are not there");
        image_free(im);
        image_free(ref);
        if (!strcmp(names[i][1], "cairo")) {
            Buf t = {0};
            pdf_text(p, 0, &t);
            CHECK(t.p && strstr(t.p, "Invoice 2026-0412\n") && strstr(t.p, "Fluffy affinities: 1 204,50 € for Ångström\nSecond line, café"), "%s: text is\n%s", names[i][0], t.p ? t.p : "");
            buf_free(&t);
        }
        pdf_close(p);
        buf_free(&b);
    }
}
// A small file put together by hand; offsets are left wrong on purpose where the reader has to cope anyway
static Pdf *by_hand(const char *resources, const char *content, const char *more) {
    Buf b = {0};
    buf_fmt(&b, "%%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj 2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1/MediaBox[0 0 200 100]>>endobj\n"
                "3 0 obj<</Type/Page/Parent 2 0 R/Resources<<%s>>/Contents 4 0 R>>endobj 4 0 obj<</Length 99999>>stream\n%s\nendstream endobj\n%s\ntrailer<</Root 1 0 R>>", resources, content, more);
    Pdf *p = pdf_open(b.p, b.n);
    buf_free(&b);
    return p;
}
static u32 pixel(Pdf *p, int x, int y) { // at 200 by 100
    Image *im = p ? pdf_render(p, 0, 200) : NULL;
    u32 c = im ? im->px[y * 200 + x] & 0xFFFFFF : 0x123456;
    image_free(im);
    pdf_close(p);
    return c;
}
static bool near(u32 a, u32 b) { for (int k = 0; k < 24; k += 8) if (abs((int)(a >> k & 255) - (int)(b >> k & 255)) > 3) return false; return true; }
static void colours(void) {
    #define IS(want, ...) do { u32 c_ = pixel(by_hand(__VA_ARGS__), 50, 50); CHECK(near(c_, want), "%06X, not %06X", c_, want); } while (0)
    IS(0xFF0000, "", "1 0 0 rg 0 0 100 100 re f", "");
    IS(0x808080, "", ".5 g 0 0 100 100 re f", "");
    IS(0xFFF200, "", "0 0 1 0 k 0 0 100 100 re f", "");
    IS(0x00FF00, "/ColorSpace<</C[/Indexed/DeviceRGB 1<FF000000FF00>]>>", "/C cs 1 sc 0 0 100 100 re f", "");
    IS(0x7F7FFF, "/ColorSpace<</C[/Separation/Blue/DeviceRGB<</FunctionType 2/Domain[0 1]/C0[1 1 1]/C1[0 0 1]/N 1>>]>>", "/C cs .5 scn 0 0 100 100 re f", "");
    IS(0x4080FF, "/ColorSpace<</C[/Separation/X/DeviceRGB 5 0 R]>>", "/C cs .5 scn 0 0 100 100 re f",
       "5 0 obj<</FunctionType 4/Domain[0 1]/Range[0 1 0 1 0 1]/Length 60>>stream\n{dup 2 div exch dup .4 gt {pop .5 1}{pop 0 0} ifelse}\nendstream endobj");
    IS(0x3FBF00, "/ColorSpace<</C[/Separation/X/DeviceRGB 5 0 R]>>", "/C cs .25 scn 0 0 100 100 re f",
       "5 0 obj<</FunctionType 0/Domain[0 1]/Range[0 1 0 1 0 1]/Size[2]/BitsPerSample 8/Filter/ASCIIHexDecode/Length 13>>stream\n00FF00FF0000>\nendstream endobj");
    IS(0x7F7F00, "/Shading<</S<</ShadingType 2/ColorSpace/DeviceRGB/Coords[0 0 100 0]/Function<</FunctionType 2/Domain[0 1]/C0[1 0 0]/C1[0 1 0]/N 1>>>>>>", "/S sh", "");
    IS(0x7F7FFF, "/ExtGState<</G<</ca .5>>>>", "/G gs 0 0 1 rg 0 0 100 100 re f", "");
    IS(0x800000, "/ExtGState<</G<</BM/Multiply>>>>", "1 0 0 rg 0 0 100 100 re f /G gs .5 g 0 0 100 100 re f", "");
    IS(0xFFFFFF, "", "q 0 0 20 20 re W n 0 g 0 0 100 100 re f Q", "");
    IS(0x0000FF, "/XObject<</F 5 0 R>>", "/F Do", "5 0 obj<</Subtype/Form/BBox[0 0 10 10]/Matrix[10 0 0 10 0 0]/Length 30>>stream\n0 0 1 rg 0 0 10 10 re f\nendstream endobj");
    IS(0x00FFFF, "", "100 0 0 100 0 0 cm BI /W 1 /H 1 /CS /RGB /BPC 8 /F /AHx ID 00FFFF> EI", "");
    IS(0xFF00FF, "/Pattern<</P 5 0 R>>", "/Pattern cs /P scn 0 0 100 100 re f", "5 0 obj<</PatternType 1/PaintType 1/TilingType 1/BBox[0 0 4 4]/XStep 4/YStep 4/Length 25>>stream\n1 0 1 rg 0 0 4 4 re f\nendstream endobj");
    IS(0x000000, "/Font<</F<</Type/Font/Subtype/Type3/FontBBox[0 0 1 1]/FontMatrix[1 0 0 1 0 0]/FirstChar 65/LastChar 65/Widths[1]/Encoding<</Differences[65/a]>>/CharProcs<</a 5 0 R>>>>>>",
       "BT /F 100 Tf (A) Tj ET", "5 0 obj<</Length 30>>stream\n1 0 0 0 1 1 d1 0 0 1 1 re f\nendstream endobj");
    #undef IS
}
static void base_fonts(void) { // fonts that are not in the file come from the system
    Pdf *p = by_hand("/Font<</H<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>/T<</Type/Font/Subtype/Type1/BaseFont/Times-Roman/Encoding/WinAnsiEncoding>>>>",
                     "BT /H 20 Tf 10 70 Td (Hello World) Tj /T 12 Tf 0 -30 Td [(Na) -20 (\\357ve \\200)] TJ ET BT /H 9 Tf 120 70 Td (right) Tj ET", "");
    Buf t = {0};
    pdf_text(p, 0, &t);
    CHECK(str_eq(t.p, "Hello World  right\nNaïve €\n"), "text is <%s>", t.p ? t.p : "");
    Image *im = pdf_render(p, 0, 400);
    int dark = 0;
    for (int i = 0; im && i < im->w * im->h; i++) dark += (im->px[i] & 255) < 128;
    CHECK(dark > 300 && dark < 6000, "%d dark pixels", dark);
    image_free(im);
    buf_free(&t);
    pdf_close(p);
}
static void damage(void) {
    static const char *const names[] = {"cairo", "images", "rc4", "aes256", "fax"};
    for (int i = 0; i < COUNT(names); i++) {
        Buf b;
        pdf_close(load(names[i], &b));
        for (int k = 0; k < 30 && b.n > 100; k++) {
            size_t n = k < 6 ? b.n * (size_t)(k + 1) / 7 : b.n;
            u8 *c = xmalloc(n);
            memcpy(c, b.p, n);
            for (int j = 0; k >= 6 && j < 1 + k % 9 * 3; j++) c[next() % n] = k % 2 ? (u8)next() : (u8)('0' + next() % 10);
            Pdf *p = pdf_open(c, n);
            free(c);
            image_free(pdf_render(p, 0, 90));
            Buf t = {0};
            pdf_text(p, 0, &t);
            buf_free(&t);
            pdf_close(p);
        }
        buf_free(&b);
    }
    static const char *const loops[] = {
        "%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 1 0 R/Kids[1 0 R 1 0 R 1 0 R]>>endobj trailer<</Root 1 0 R>>",
        "%PDF-1.4\n1 0 obj 1 0 R endobj trailer<</Root 1 0 R>>", "%PDF-1.4\ntrailer<</Root 1 0 R/Prev 9>>startxref 9", "%PDF", "%PDF-1.7 [[[[[[[[[[[[[[[[[[[[[[["};
    for (int i = 0; i < COUNT(loops); i++) { double t = work_s(); pdf_close(pdf_open(loops[i], strlen(loops[i]))); CHECK(work_s() - t < 1, "loop %d", i); }
    pdf_close(by_hand("/XObject<</F 5 0 R>>", "/F Do /F Do", "5 0 obj<</Subtype/Form/BBox[0 0 9 9]/Resources<</XObject<</F 5 0 R>>>>/Length 9>>stream\n/F Do /F Do\nendstream endobj"));
    double t = work_s();
    pixel(by_hand("/XObject<</F 5 0 R>>", "/F Do /F Do", "5 0 obj<</Subtype/Form/BBox[0 0 99 99]/Resources<</XObject<</F 5 0 R>>>>/Length 9>>stream\n/F Do /F Do\nendstream endobj"), 5, 5);
    CHECK(work_s() - t < 2, "a form that draws itself stops");
    CHECK(!pdf_pages(NULL) && !pdf_render(NULL, 0, 10), "no file at all");
}
static Image *page_held(void *user, int i) { return image_hold(((Image **)user)[i]); }
static void writing(void) {
    Image *page[3];
    for (int k = 0; k < 3; k++) page[k] = image_new(k == 2 ? 283 : 200, k == 2 ? 200 : 283);
    for (int k = 0; k < 3; k++) for (int y = 0; y < page[k]->h; y++) for (int x = 0; x < page[k]->w; x++) {
        u32 v = k == 0 ? (x / 9 + y / 7) % 3 ? 0xFFFFFF : 0x202020 : k == 1 ? (u32)(x * 255 / 200) << 16 | (u32)(y * 255 / 283) << 8 | 60 : (u32)((x + y) / 3 & 255) * 0x010101u;
        page[k]->px[y * page[k]->w + x] = 0xFF000000u | v;
    }
    Buf b = {0};
    CHECK(pdf_write_pages(page_held, page, 3, &b), "writes");
    CHECK(!pdf_write_pages(page_held, page, 0, &b), "no pages, no file");
    Pdf *p = pdf_open(b.p, b.n);
    CHECK(p && pdf_pages(p) == 3, "three pages come back");
    for (int k = 0; k < 3 && p; k++) {
        Image *im = pdf_render(p, k, page[k]->w);
        CHECK(im && difference(im, page[k]) < 1.5, "page %d differs by %.2f", k, im ? difference(im, page[k]) : -1);
        image_free(im);
    }
    pdf_close(p);
    buf_free(&b);
    for (int k = 0; k < 3; k++) image_free(page[k]);
}
int main(void) {
    rendering();
    colours();
    base_fonts();
    writing();
    damage();
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
