// uses: base/base.c pim/pdf*.c draw/image*.c draw/inflate.c crypto/hash.c crypto/aead.c
// Small files that ask for hours of work: every decoder has to stop by itself after about
// two seconds, show what it has, and stop at once when it is told to.
#include "pim/pim.h"
#include <math.h>
#include <pthread.h>
#include "steady.h"

static int bad;
#define CHECK(ok, ...) do { if (!(ok)) { bad++; printf("  "); printf(__VA_ARGS__); printf("  (%s:%d)\n", __FILE__, __LINE__); } } while (0)

#ifdef __SANITIZE_ADDRESS__
enum { SLOWER = 12 };
#else
enum { SLOWER = 1 };
#endif
// Time that this thread has really worked, on a machine at rest: see tired() in steady.h
static double before;
static double begin(void) { before = tired(); return work_s(); }
// Somebody else's load can come in the middle, where neither look sees it. What is really too slow is so every time: three tries, the best counts
enum { TRIES = 3 };
static bool in_time(double from, double most) { return work_s() - from < most * SLOWER * MAX(before, tired()); }
static void within(const char *what, double from, double most) {
    double t = work_s() - from, slow = MAX(before, tired());
    if (getenv("TIMES")) printf("%-44s %5.0f ms, everything takes %.1f times as long\n", what, t * 1e3, slow);
    CHECK(t < most * SLOWER * slow, "%s: %.1f s, where everything takes %.1f times as long", what, t, slow);
}

// ── Making the files ────────────────────────────────────────────
static void be(Buf *b, u32 v, int n) { while (n--) buf_ch(b, (char)(v >> (8 * n))); }
static void le(Buf *b, u32 v, int n) { for (int i = 0; i < n; i++) buf_ch(b, i < 4 ? (char)(v >> (8 * i)) : 0); }
static void repeat(Buf *b, const char *s, int n) { while (n--) buf_str(b, s); }
static void png_chunk(Buf *b, const char *tag, const void *p, size_t n) { be(b, (u32)n, 4); buf_str(b, tag); if (n) buf_add(b, p, n); be(b, 0, 4); }
static void png_with(Buf *b, u32 w, u32 h, int depth, int type, const Buf *z) {
    Buf hd = {0};
    be(&hd, w, 4); be(&hd, h, 4); be(&hd, (u32)depth << 24 | (u32)type << 16, 4); be(&hd, 0, 1);
    buf_add(b, "\x89PNG\r\n\x1a\n", 8);
    png_chunk(b, "IHDR", hd.p, hd.n);
    png_chunk(b, "IDAT", z->p, z->n);
    png_chunk(b, "IEND", "", 0);
    buf_free(&hd);
}
static void segment(Buf *b, int marker, const void *p, size_t n) { be(b, 0xFF00u | (u32)marker, 2); be(b, (u32)n + 2, 2); buf_add(b, p, n); }

static bool wanted(const char *what) { const char *only = getenv("ONLY"); return !only || strstr(what, only); }
static void image(const char *what, Buf *b, bool shows) { // decodes, and frees the file
    if (!wanted(what)) { buf_free(b); return; }
    double t;
    Image *im = NULL;
    for (int i = 0; i < TRIES; i++) {
        image_free(im);
        t = begin();
        im = image_decode(b->p, b->n);
        if (in_time(t, 2.2)) break;
    }
    within(what, t, 2.2);
    CHECK(!shows || im, "%s: nothing to see", what);
    image_free(im);
    buf_free(b);
}

// ── Pictures ────────────────────────────────────────────────────
static void deflate_files(void) {
    // Two megabytes of blocks that hold nothing but their own tables: type 2, 257 + 1 codes, 4 + 14 code lengths, all
    // coded so that only the end-of-block symbol exists (and one distance)
    Buf z = {0}, b = {0};
    u64 bits = 0;
    int nb = 0;
    buf_add(&z, "\x78\x01", 2);
    #define PUT(v, n) do { bits |= (u64)(v) << nb; for (nb += (n); nb >= 8; nb -= 8, bits >>= 8) buf_ch(&z, (char)bits); } while (0)
    while (z.n < 2000000) {
        PUT(0, 1); PUT(2, 2); PUT(0, 5); PUT(0, 5); PUT(14, 4);
        for (int i = 0; i < 18; i++) PUT(i == 2 || i == 17 ? 1 : 0, 3); // the order starts 16 17 18 0 ..., 17th is 14, 18th is 1
        PUT(1, 1); PUT(127, 7); PUT(1, 1); PUT(107, 7); // 18: 138 zeros, then 118
        PUT(0, 1); PUT(0, 1);                           // a one for symbol 256, a one for the distance
        PUT(0, 1);                                      // the end of the block
    }
    #undef PUT
    Buf out = {0};
    double t = begin();
    inflate_raw((u8 *)z.p + 2, z.n - 2, &out, 1 << 20, NULL);
    within("empty blocks, on their own", t, 2.2);
    buf_free(&out);
    png_with(&b, 8000, 8000, 8, 6, &z);
    image("PNG of empty blocks", &b, false);
    z.n = 0;
    u8 *zero = xcalloc(1, 40 << 20);
    zlib_deflate(zero, 40 << 20, &z);
    free(zero);
    png_with(&b, 8000, 8000, 8, 6, &z);
    image("PNG of 64 million pixels", &b, true);
    png_with(&b, 8000, 8000, 16, 6, &z);
    image("the same with 16 bits", &b, true);
    buf_free(&z);
}
static void jpeg_files(void) {
    for (int kind = 0; kind < 3; kind++) {
        Buf b = {0};
        u8 q[65] = {0}, sof[] = {8, 0x1F, 0x40, 0x1F, 0x40, 1, 1, 0x11, 0}; // 8000 x 8000, grey
        memset(q + 1, 1, 64);
        buf_add(&b, "\xFF\xD8", 2);
        segment(&b, 0xDB, q, 65);
        segment(&b, kind == 2 ? 0xCA : 0xC2, sof, sizeof sof); // the third is arithmetic, which nobody reads
        // Codes: DC one symbol 0; AC 0xE0 (a run of 16384 blocks and more) and 0x01
        u8 dc[] = {0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1}, ac[] = {0x10, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xE0, 0x01};
        segment(&b, 0xC4, dc, sizeof dc);
        segment(&b, 0xC4, ac, sizeof ac);
        u8 one[] = {1, 1, 0, 1, 63, 0x01};
        if (kind == 1) { // every coefficient of a million blocks set first, so that each later scan has to look at them all
            segment(&b, 0xDA, one, sizeof one);
            for (int i = 0; i < 1000000; i++) buf_ch(&b, 0x55);
        }
        for (int s = 0; s < 190; s++) {
            u8 scan[] = {1, 1, 0, 1, 63, 0x10};
            segment(&b, 0xDA, scan, sizeof scan);
            for (int i = 0; i < 62; i++) be(&b, 0x3FFE, 2); // 00, then 14 bits: nearly 32768 blocks each
        }
        image(kind == 0 ? "progressive JPEG, 190 scans" : kind == 1 ? "190 scans over a full picture" : "arithmetic JPEG", &b, kind != 2);
    }
}
static void two_frames(void) { // a baseline picture that calls itself progressive afterwards
    Buf b = {0};
    Image *im = image_new(16, 16);
    jpeg_encode(im->px, 16, 16, 16, 80, &b);
    image_free(im);
    b.n -= 2;
    segment(&b, 0xC2, (u8[]){8, 0, 16, 0, 16, 1, 1, 0x11, 0}, 9);
    segment(&b, 0xDA, (u8[]){1, 1, 0, 0, 63, 0}, 6);
    image("JPEG with two frames", &b, true);
}
static void gif_files(void) {
    Buf b = {0};
    buf_add(&b, "GIF89a\1\0\1\0\x80\0\0\0\0\0\xFF\xFF\xFF", 19);
    for (int i = 0; i < 300000; i++) buf_add(&b, ",\0\0\0\0\x01\0\xFF\xFF\0\x02\0", 12); // frames 1 x 65535 with nothing in them
    image("GIF of 300000 tall frames", &b, true);
    // Strings of growing length: a row of the same pixel as LZW likes it best, in a frame far larger than the picture
    buf_add(&b, "GIF89a\1\0\1\0\x80\0\0\0\0\0\xFF\xFF\xFF", 19);
    for (int f = 0; f < 150; f++) {
        buf_add(&b, ",\0\0\0\0\x40\x1F\x40\x1F\0\x02", 11);
        u32 bits = 4;
        int nb = 3, size = 3, in = 0;
        Buf row = {0};
        for (int c = 6, next = 6; c < 4096 || in < 9000; in++) {
            int code = in == 0 ? 0 : MIN(c, 4095);
            bits |= (u32)code << nb;
            for (nb += size; nb >= 8; nb -= 8, bits >>= 8) buf_ch(&row, (char)bits);
            if (in) { c++; if (next < 4096 && ++next == 1 << size && size < 12) size++; }
        }
        for (size_t at = 0; at < row.n; at += 255) { size_t n = MIN(row.n - at, 255); buf_ch(&b, (char)n); buf_add(&b, row.p + at, n); }
        buf_ch(&b, 0);
        buf_free(&row);
    }
    image("GIF with long strings", &b, true);
    // A large picture, over and over
    buf_add(&b, "GIF89a\xE8\x03\xE8\x03\x80\0\0\0\0\0\xFF\xFF\xFF", 19);
    for (int i = 0; i < 100000; i++) buf_add(&b, "!\xF9\4\x0C\0\0\0\0,\0\0\0\0\1\0\1\0\0\x02\0", 20);
    image("GIF of a million pixels, 100000 frames", &b, true);
}
static void webp_files(void) {
    // Lossless, 8000 x 8000, five codes of one symbol each: thirty bytes
    Buf v = {0}, b = {0};
    be(&v, 0x2F, 1);
    le(&v, 7999 | 7999u << 14, 4);
    buf_add(&v, "\x88\x88\x08\0\0\0\0\0", 8);
    for (int moving = 0; moving < 2; moving++) {
        buf_str(&b, "RIFF"); le(&b, 0x7FFFFFFF, 4); buf_str(&b, "WEBP");
        if (moving) { buf_str(&b, "VP8X"); le(&b, 10, 4); le(&b, 2, 4); le(&b, 0, 3); le(&b, 0, 3); }
        for (int i = 0; i < (moving ? 20000 : 1); i++) {
            if (moving) { buf_str(&b, "ANMF"); le(&b, 16 + 8 + (u32)v.n + 1, 4); le(&b, 0, 16); }
            buf_str(&b, "VP8L"); le(&b, (u32)v.n, 4); buf_add(&b, v.p, v.n); buf_ch(&b, 0);
            if (moving && v.n % 2 == 0) buf_ch(&b, 0);
        }
        image(moving ? "WebP, 20000 huge frames" : "WebP of 64 million pixels", &b, false);
    }
    // Lossy, 8000 x 8000, nothing after the header
    buf_str(&b, "RIFF"); le(&b, 0x7FFFFFFF, 4); buf_str(&b, "WEBPVP8 "); le(&b, 300000, 4);
    le(&b, 280000 << 5 | 0x10, 3); buf_add(&b, "\x9D\x01\x2A\x40\x1F\x40\x1F", 7);
    for (int i = 0; i < 300000; i++) buf_ch(&b, (char)(i * 7 + (i >> 8)));
    image("lossy WebP of noise", &b, true);
    // The same size out of a few hundred bytes: a letter may bring hundreds of them, so each gets much less time
    // than with 100 KB behind it. Compared with each other, since a busy machine slows both
    if (wanted("tiny WebP of 64 million pixels")) {
        double took[2] = {1, 1};
        for (int k = 0; k < 10 && took[0] >= .65 * took[1]; k++) for (int big = 0; big < 2; big++) { // again, if the machine did something else during one of them
            buf_str(&b, "RIFF"); le(&b, 0x7FFFFFFF, 4); buf_str(&b, "WEBPVP8 "); le(&b, 500, 4);
            le(&b, 400 << 5 | 0x10, 3); buf_add(&b, "\x9D\x01\x2A\x40\x1F\x40\x1F", 7);
            for (int i = 0; i < 490 + big * 100000; i++) buf_ch(&b, 0x22);
            double t = work_s();
            Image *im = image_decode(b.p, b.n);
            took[big] = work_s() - t;
            CHECK(im, "tiny WebP: nothing to see");
            image_free(im);
            buf_free(&b);
        }
        if (getenv("TIMES")) printf("%-44s %5.0f ms, larger %.0f ms\n", "tiny WebP of 64 million pixels", took[0] * 1e3, took[1] * 1e3);
        CHECK(took[0] < .65 * took[1], "500 bytes get %.0f ms, 100 KB %.0f ms", took[0] * 1e3, took[1] * 1e3);
    }
    buf_free(&v);
}
static void bitmap_files(void) {
    Buf b = {0};
    le(&b, 0, 2); le(&b, 1, 2); le(&b, 65535, 2);
    for (int i = 0; i < 65535; i++) { le(&b, 0, 4); le(&b, 1 | 32 << 16, 4); le(&b, 2000000, 4); le(&b, 6 + 65535 * 16, 4); }
    le(&b, 40, 4); le(&b, 8000, 4); le(&b, 16000, 4); le(&b, 1 | 32 << 16, 4); le(&b, 9, 4); le(&b, 0, 20);
    image("ICO of 65535 broken pictures", &b, false);
    buf_str(&b, "BM"); le(&b, 0, 8); le(&b, 54, 4); le(&b, 40, 4); le(&b, 8000, 4); le(&b, 8000, 4); le(&b, 1 | 8 << 16, 4); le(&b, 1, 4); le(&b, 0, 20);
    for (int i = 0; i < 500000; i++) buf_add(&b, i % 32 ? "\xFF\x01" : "\0\0", 2);
    image("BMP with runs", &b, true);
}
static void svg_files(void) {
    #define HEAD "<svg xmlns='http://www.w3.org/2000/svg' width='2000' height='2000'>"
    Buf b = {0};
    buf_str(&b, HEAD "<defs><g id='a0'><circle cx='1000' cy='1000' r='900' stroke='red' stroke-width='90' opacity='.5'/></g>");
    for (int i = 1; i < 40; i++) buf_fmt(&b, "<g id='a%d'><use href='#a%d'/><use href='#a%d'/></g>", i, i - 1, i - 1);
    buf_str(&b, "</defs><use href='#a39'/></svg>");
    image("SVG, 2^39 circles", &b, true);
    buf_str(&b, HEAD "<path d='M0 0");
    for (u32 i = 0, s = 1; i < 400000; i++, s = s * 1103515245 + 12345) buf_fmt(&b, "L%u %u", s >> 21, s >> 10 & 2047);
    buf_str(&b, "'/></svg>");
    image("SVG path of 400000 crossing lines", &b, true);
    buf_str(&b, HEAD "<path stroke='red' stroke-width='300' stroke-linejoin='round' stroke-dasharray='.1' d='M0 0");
    for (int i = 0; i < 40000; i++) buf_fmt(&b, "C%d 0 0 %d 2000 2000", i % 2000, i % 1999);
    buf_str(&b, "'/></svg>");
    image("SVG with 40000 dashed curves", &b, true);
    buf_str(&b, HEAD "<defs>");
    for (int i = 0; i < 12; i++) buf_fmt(&b, "<pattern id='p%d' width='.01' height='.01'><rect width='2000' height='2000' fill='url(#p%d)'/><rect width='2000' height='2000' fill='url(#p%d)'/></pattern>", i, i + 1, i + 1);
    buf_str(&b, "</defs><rect width='2000' height='2000' fill='url(#p0)'/></svg>");
    image("SVG patterns of patterns", &b, true);
    buf_str(&b, HEAD "<defs>");
    for (int i = 0; i < 12; i++) buf_fmt(&b, "<mask id='m%d'><g mask='url(#m%d)'><rect width='2000' height='2000' fill='#fff'/><rect width='2000' height='2000' fill='#fff' mask='url(#m%d)'/></g></mask>", i, i + 1, i + 1);
    buf_str(&b, "</defs><rect width='2000' height='2000' mask='url(#m0)'/></svg>");
    image("SVG masks of masks", &b, true);
    buf_str(&b, HEAD "<style>");
    for (int i = 0; i < 4000; i++) buf_fmt(&b, "g g g g g g g g .x%d{fill:red}", i);
    buf_str(&b, "</style>");
    repeat(&b, "<g>", 60);
    for (int i = 0; i < 20000; i++) buf_str(&b, "<rect class='a b c d e f x' width='1' height='1'/>");
    buf_str(&b, "</svg>");
    image("SVG with 4000 rules", &b, true);
    buf_str(&b, HEAD);
    for (int i = 0; i < 20000; i++) buf_fmt(&b, "<rect id='i%d' width='9' height='9' fill='url(#none%d)'/>", i, i);
    buf_str(&b, "</svg>");
    image("SVG with 20000 names", &b, true);
    buf_str(&b, HEAD "<text font-size='900' stroke='red' fill='none' stroke-width='50'>");
    for (int i = 0; i < 100000; i++) buf_utf8(&b, 0x4E00 + (u32)i % 20000);
    buf_str(&b, "</text></svg>");
    image("SVG text of 100000 large letters", &b, true);
    #undef HEAD
}

// ── PDF ─────────────────────────────────────────────────────────
static void pdf(const char *what, const char *resources, const char *content, const char *more) {
    Buf b = {0}, t = {0};
    if (!wanted(what)) return;
    buf_fmt(&b, "%%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj 2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1/MediaBox[0 0 600 600]>>endobj\n"
                "3 0 obj<</Type/Page/Parent 2 0 R/Resources<<%s>>/Contents 4 0 R>>endobj 4 0 obj<<>>stream\n%s\nendstream endobj\n%s\ntrailer<</Root 1 0 R>>", resources, content, more);
    double from = begin();
    Pdf *p = pdf_open(b.p, b.n);
    within(what, from, 2);
    CHECK(p, "%s: does not open", what);
    Image *im = NULL;
    for (int i = 0; i < TRIES; i++) {
        image_free(im);
        from = begin();
        im = pdf_render(p, 0, 900);
        if (in_time(from, 4.5)) break;
    }
    within("  its picture", from, 4.5);
    CHECK(im, "%s: no picture", what);
    image_free(im);
    from = begin();
    pdf_text(p, 0, &t);
    within("  its text", from, 2.5);
    buf_free(&t);
    pdf_close(p);
    buf_free(&b);
}
static void pdf_files(void) {
    Buf a = {0}, m = {0};
    // Forms and patterns that hold themselves or two of the next
    for (int i = 5; i < 45; i++) buf_fmt(&m, "%d 0 obj<</Subtype/Form/BBox[0 0 600 600]/Group<</S/Transparency>>/Resources<</ExtGState<</G<</ca .9>>>>/XObject<</F %d 0 R>>>>>>stream\n/G gs /F Do /F Do 0 0 600 600 re f\nendstream endobj\n", i, i + 1);
    pdf("PDF forms, two in each", "/XObject<</F 5 0 R>>", "/F Do", m.p);
    m.n = 0;
    for (int i = 5; i < 45; i++) buf_fmt(&m, "%d 0 obj<</PatternType 1/PaintType 1/TilingType 1/BBox[0 0 9 9]/XStep 9/YStep 9/Resources<</Pattern<</P %d 0 R>>>>>>stream\n/Pattern cs /P scn 0 0 9 9 re f 1 1 9 9 re f\nendstream endobj\n", i, i + 1);
    pdf("PDF patterns in patterns", "/Pattern<</P 5 0 R>>", "/Pattern cs /P scn 0 0 600 600 re f", m.p);
    // A program of 15000 words for every pixel
    m.n = 0;
    buf_str(&m, "5 0 obj<</FunctionType 4/Domain[0 600 0 600]/Range[0 1 0 1 0 1]>>stream\n{");
    repeat(&m, "exch dup sin exch add ", 4000);
    buf_str(&m, "dup dup}\nendstream endobj");
    repeat(&a, "/S sh ", 1000);
    pdf("PDF function over a page", "/Shading<</S<</ShadingType 1/ColorSpace/DeviceRGB/Domain[0 600 0 600]/Function 5 0 R>>>>", a.p, m.p);
    // Functions made of functions made of functions
    m.n = 0;
    for (int i = 5; i < 13; i++) { buf_fmt(&m, "%d 0 obj[", i); for (int k = 0; k < 32; k++) buf_fmt(&m, "%d 0 R ", i + 1); buf_str(&m, "]endobj\n"); }
    buf_str(&m, "13 0 obj<</FunctionType 2/Domain[0 1]/N 2>>endobj");
    pdf("PDF functions of functions", "/Shading<</S<</ShadingType 2/ColorSpace/DeviceRGB/Coords[0 0 1 1]/Function 5 0 R>>>>", a.p, m.p);
    // The same large picture again and again, each time read anew
    m.n = a.n = 0;
    Buf z = {0};
    u8 *zero = xcalloc(1, 6000 * 6000);
    zlib_deflate(zero, 6000 * 6000, &z);
    free(zero);
    for (int i = 5; i < 25; i++) {
        buf_fmt(&m, "%d 0 obj<</Subtype/Image/Width 6000/Height 6000/ColorSpace/DeviceGray/BitsPerComponent 8/Filter[/ASCIIHexDecode/FlateDecode]>>stream\n", i);
        for (size_t k = 0; k < z.n; k++) buf_fmt(&m, "%02X", (u8)z.p[k]);
        buf_str(&m, ">\nendstream endobj\n");
    }
    for (int k = 0; k < 50; k++) for (int i = 5; i < 25; i++) buf_fmt(&a, "/I%d Do ", i);
    Buf res = {0};
    buf_str(&res, "/XObject<<");
    for (int i = 5; i < 25; i++) buf_fmt(&res, "/I%d %d 0 R", i, i);
    buf_str(&res, ">>");
    pdf("PDF of twenty large pictures", res.p, a.p, m.p);
    buf_free(&z);
    buf_free(&res);
    // LZW that unpacks to a picture of strings; a fax without an end
    m.n = 0;
    buf_str(&m, "5 0 obj<</Subtype/Image/Width 8000/Height 8000/ColorSpace/DeviceGray/BitsPerComponent 1/Filter/CCITTFaxDecode/DecodeParms<</K 0/Columns 60000>>>>stream\n");
    for (int i = 0; i < 1000000; i++) buf_ch(&m, (char)(i * 37 >> 3 | 1));
    buf_str(&m, "\nendstream endobj");
    pdf("PDF with a fax of noise", "/XObject<</I 5 0 R>>", "/I Do", m.p);
    // Objects that all pretend to be streams and reach to the end of the file
    m.n = 0;
    for (int i = 5; i < 30000; i++) buf_fmt(&m, "%d 0 obj<</Length %d 0 R>>stream\nendobj\n", i, i + 1);
    pdf("PDF with 30000 open streams", "", "", m.p);
    m.n = 0;
    repeat(&m, "trailer<<", 200000);
    pdf("PDF of trailers", "", "", m.p);
    a.n = 0;
    repeat(&a, "q 0 0 600 600 re W n 300 300 m 600 600 0 600 0 0 c W n ", 400);
    repeat(&a, "q 1 0 0 1 0 0 cm ", 100000);
    pdf("PDF with deep clips", "", a.p, "");
    a.n = 0;
    buf_str(&a, "[.01] 0 d 200 w 1 j 1 J ");
    for (int i = 0; i < 30000; i++) buf_fmt(&a, "%d 0 m 0 600 600 0 %d 600 c S ", i % 600, i % 599);
    pdf("PDF with 30000 dashed curves", "", a.p, "");
    buf_free(&a);
    buf_free(&m);
}

// ── Being told to stop ──────────────────────────────────────────
static bool stop;
static double told; // by what the thread had worked that is told
static clockid_t its;
static double worked(void) { struct timespec t; clock_gettime(its, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void *tell(void *unused) {
    (void)unused;
    usleep(100000);
    told = worked();
    __atomic_store_n(&stop, true, __ATOMIC_RELEASE);
    return NULL;
}
static void stopping(void) {
    Buf files[3] = {0};
    buf_str(&files[0], "<svg xmlns='http://www.w3.org/2000/svg' width='2000' height='2000'><defs><g id='a0'><circle cx='1000' cy='1000' r='900' opacity='.5'/></g>");
    for (int i = 1; i < 40; i++) buf_fmt(&files[0], "<g id='a%d'><use href='#a%d'/><use href='#a%d'/></g>", i, i - 1, i - 1);
    buf_str(&files[0], "</defs><use href='#a39'/></svg>");
    Buf z = {0};
    u8 *zero = xcalloc(1, 40 << 20);
    zlib_deflate(zero, 40 << 20, &z);
    free(zero);
    png_with(&files[1], 8000, 8000, 8, 6, &z);
    buf_free(&z);
    Image *big = image_new(5000, 5000);
    for (int i = 0; i < 25000000; i += 3) big->px[i] = 0xFF000000u | (u32)i;
    jpeg_encode(big->px, 5000, 5000, 5000, 95, &files[2]);
    image_cancel(&stop);
    pthread_getcpuclockid(pthread_self(), &its);
    for (int i = 0; i < 4; i++) {
        pthread_t t;
        stop = false;
        pthread_create(&t, NULL, tell, NULL);
        Image *im = NULL;
        do { image_free(im); im = i < 3 ? image_decode(files[i].p, files[i].n) : image_scale(big, 4000, 4000); } while (im);
        double late = worked();
        pthread_join(t, NULL);
        late -= told;
        CHECK(__atomic_load_n(&stop, __ATOMIC_ACQUIRE) && late < .1 * SLOWER + .3, "file %d stopped %.0f ms after it was told to", i, late * 1e3);
        CHECK(!image_decode(files[1].p, files[1].n), "and stays stopped");
    }
    image_cancel(NULL);
    Image *small = image_scale(big, 10, 10);
    CHECK(small, "works again afterwards");
    image_free(small);
    image_free(big);
    for (int i = 0; i < 3; i++) buf_free(&files[i]);
}
int main(int argc, char **argv) {
    if (argc > 1) { void (*one[])(void) = {deflate_files, jpeg_files, gif_files, webp_files, bitmap_files, svg_files, pdf_files, stopping}; one[atoi(argv[1]) % 8](); return bad != 0; }
    deflate_files();
    jpeg_files();
    two_frames();
    gif_files();
    webp_files();
    bitmap_files();
    svg_files();
    pdf_files();
    stopping();
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
