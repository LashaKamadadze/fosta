// uses: base/base.c draw/image*.c draw/inflate.c
// Pictures against what other programs read from the same files (tests/media/make.py), and against damage.
#include "draw/image.h"
#include "steady.h"
#include <dirent.h>
#include <math.h>
#include <unistd.h>

static int bad;
#define CHECK(ok, ...) do { if (!(ok)) { bad++; printf("  "); printf(__VA_ARGS__); printf("  (%s:%d)\n", __FILE__, __LINE__); } } while (0)
static u32 next(void) { static u32 s = 12345; s ^= s << 13; s ^= s >> 17; return s ^= s << 5; }

static Image *reference(const char *path) {
    Buf z = {0}, b = {0};
    char p[600];
    snprintf(p, sizeof p, "%s.ref.gz", path);
    Image *im = NULL;
    if (read_file(p, &z) && gzip_inflate((u8 *)z.p, z.n, &b, 64 << 20) && b.n >= 12) {
        u32 h[3];
        memcpy(h, b.p, 12);
        size_t n = (size_t)h[0] * h[1] * h[2] * 4;
        if (b.n == 12 + n) {
            im = image_new((int)h[0], (int)h[1]);
            im->frames = (int)h[2];
            im->px = xrealloc(im->px, n);
            memcpy(im->px, b.p + 12, n);
        }
    }
    buf_free(&z);
    buf_free(&b);
    return im;
}
static double difference(const Image *a, const Image *b) { // mean, per channel
    size_t n = (size_t)a->w * (size_t)a->h * (size_t)a->frames, sum = 0;
    for (size_t i = 0; i < n; i++) for (int k = 0; k < 32; k += 8) sum += (size_t)abs((int)(a->px[i] >> k & 255) - (int)(b->px[i] >> k & 255));
    return (double)sum / (double)n / 4;
}
// The size told by the first bytes is the one the picture has, or none: never another
static bool sized(const char *name, const void *p, size_t n, const Image *im) {
    int w = 0, h = 0;
    bool got = image_size_of(p, n, &w, &h);
    if (got && im) CHECK(w == im->w && h == im->h, "%s: %d x %d said, %d x %d there", name, w, h, im->w, im->h);
    return got;
}
static void files(void) {
    DIR *d = opendir("tests/media");
    int seen = 0;
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[400];
        if (!strchr(e->d_name, '.') || str_ends(e->d_name, ".gz") || str_ends(e->d_name, ".py") || str_ends(e->d_name, ".pdf") || e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "tests/media/%s", e->d_name);
        Buf b = {0};
        CHECK(read_file(path, &b), "cannot read %s", path);
        Image *im = image_decode(b.p, b.n), *ref = reference(path);
        CHECK(im && ref, "%s: not decoded, or no reference", e->d_name);
        if (im && ref) {
            // JPEG is lossy arithmetic and SVG a matter of taste at the edges; everything else is exact, but for rounding
            double most = str_ends(path, ".svg") ? 1.2 : str_ends(path, ".jpg") ? .3 : strstr(path, "-16.png") ? .3 : str_ends(path, ".ico") ? .5 : .01;
            CHECK(im->w == ref->w && im->h == ref->h && im->frames == ref->frames, "%s: %dx%d, %d frames", e->d_name, im->w, im->h, im->frames);
            if (im->w == ref->w && im->h == ref->h && im->frames == ref->frames) CHECK(difference(im, ref) <= most, "%s: differs by %.3f", e->d_name, difference(im, ref));
            if (im->frames > 1) CHECK(im->delay_ms && im->delay_ms[0] == 50 && im->delay_ms[im->frames - 1] == 40, "%s: delays", e->d_name);
        }
        CHECK(sized(e->d_name, b.p, b.n, im) || str_ends(path, ".ico"), "%s: its size is not found", e->d_name);
        for (size_t n = 0; n < MIN(b.n, (size_t)2000); n++) { u8 *part = xmalloc(n + 1); memcpy(part, b.p, n); sized(e->d_name, part, n, im); free(part); }
        CHECK(sized(e->d_name, b.p, MIN(b.n, (size_t)700), im) || str_ends(path, ".ico") || str_ends(path, ".svg"), "%s: its first bytes do not tell the size", e->d_name);
        image_free(im);
        image_free(ref);
        // Cut off, and with bytes changed: anything may come out, but nothing may go wrong
        for (int k = 0; k < 24 && b.n > 16; k++) {
            size_t n = k < 6 ? b.n * (size_t)(k + 1) / 7 : b.n;
            u8 *copy = xmalloc(n);
            memcpy(copy, b.p, n);
            for (int j = 0; k >= 6 && j < 1 + k % 5; j++) copy[next() % (k % 2 ? n : MIN(n, 120))] = (u8)next();
            Image *hurt = image_decode(copy, n);
            sized(e->d_name, copy, n, hurt);
            image_free(hurt);
            free(copy);
        }
        buf_free(&b);
        seen++;
    }
    if (d) closedir(d);
    CHECK(seen >= 45, "only %d files in tests/media; run from the project's directory", seen);
}
static void inflating(void) {
    // Three kinds of data through both directions, and with limits
    for (int kind = 0; kind < 4; kind++) for (int k = 0; k < 6; k++) {
        size_t n = (size_t[]){0, 1, 5, 300, 70000, 1000000}[k];
        u8 *p = xmalloc(n + 1);
        for (size_t i = 0; i < n; i++) p[i] = (u8)(kind == 0 ? 0 : kind == 1 ? next() : kind == 2 ? (u8)"the quick brown fox "[(i + i / 997) % 20] : (next() & 7) + i / 5000);
        Buf z = {0}, o = {0};
        zlib_deflate(p, n, &z);
        CHECK(zlib_inflate((u8 *)z.p, z.n, &o, n) && o.n == n && (!n || !memcmp(o.p, p, n)), "deflate and back, kind %d size %zu", kind, n);
        CHECK(kind == 1 || n < 70000 || z.n < n * 6 / 10, "kind %d: %zu bytes became %zu", kind, n, z.n);
        if (n > 10) {
            o.n = 0;
            CHECK(!zlib_inflate((u8 *)z.p, z.n, &o, n - 1) && o.n <= n - 1, "the limit holds");
            o.n = 0;
            CHECK(!zlib_inflate((u8 *)z.p, z.n / 2, &o, n) && o.n < n && !memcmp(o.p, p, o.n), "half a stream gives the first part");
        }
        buf_free(&z);
        buf_free(&o);
        free(p);
    }
    // RFC 1951, a stored block, then a fixed one: "abc" "aaaaaaaaaa"
    static const u8 stored[] = {0, 3, 0, 0xFC, 0xFF, 'a', 'b', 'c', 0x4B, 0x4C, 0x84, 0x01, 0x00};
    Buf o = {0};
    size_t used = 0;
    CHECK(inflate_raw(stored, sizeof stored, &o, 100, &used) && o.n == 13 && !memcmp(o.p, "abcaaaaaaaaaa", 13), "stored and fixed blocks: %.*s", (int)o.n, o.p ? o.p : "");
    CHECK(used == sizeof stored, "used %zu", used);
    buf_free(&o);
    CHECK(crc32_of("123456789", 9, 0) == 0xCBF43926u, "crc32");
}
static void writing(void) {
    Image *im = image_new(61, 47);
    for (int i = 0; i < 61 * 47; i++) { u32 a = i % 3 ? 255 : next() & 255; im->px[i] = a << 24 | (next() % (a + 1)) << 16 | (u32)(i % 61) * a / 61 << 8 | a / 2; }
    Buf b = {0};
    png_encode(im->px, im->w, im->h, im->w, &b);
    Image *back = image_decode(b.p, b.n);
    CHECK(back && back->w == 61 && back->h == 47 && difference(im, back) < .01, "PNG with alpha comes back");
    image_free(back);
    for (int i = 0; i < 61 * 47; i++) im->px[i] = 0xFF000000u | (u32)(i % 61 * 4) << 16 | (u32)(i / 61 * 5) << 8 | 90;
    b.n = 0;
    png_encode(im->px, im->w, im->h, im->w, &b);
    back = image_decode(b.p, b.n);
    CHECK(back && back->opaque && !memcmp(im->px, back->px, 61 * 47 * 4), "opaque PNG comes back exactly");
    image_free(back);
    for (int q = 40; q <= 100; q += 30) {
        b.n = 0;
        jpeg_encode(im->px, im->w, im->h, im->w, q, &b);
        back = image_decode(b.p, b.n);
        CHECK(back && back->w == 61 && back->h == 47 && difference(im, back) < (q < 50 ? 4 : 2), "JPEG at %d: %.2f", q, back ? difference(im, back) : -1);
        image_free(back);
    }
    buf_free(&b);
    image_free(im);
}
static void scaling(void) {
    Image *im = image_new(120, 90);
    for (int y = 0; y < 90; y++) for (int x = 0; x < 120; x++) im->px[y * 120 + x] = 0xFF000000u | (u32)(x * 2) << 16 | (u32)(y * 2) << 8 | 77;
    im->opaque = true;
    Image *half = image_scale(im, 40, 30), *more = image_scale(im, 360, 270), *same = image_scale(im, 120, 90), *odd = image_scale(im, 1, 7);
    CHECK(half && (half->px[15 * 40 + 20] >> 16 & 255) == 122 && (half->px[15 * 40 + 20] >> 8 & 255) == 92, "a third: each pixel the mean of nine");
    CHECK(more && abs((int)(more->px[135 * 360 + 180] >> 16 & 255) - 119) <= 1 && more->px[0] == im->px[0], "three times larger");
    CHECK(same && !memcmp(same->px, im->px, 120 * 90 * 4), "the same size changes nothing");
    CHECK(odd && abs((int)(odd->px[0] >> 16 & 255) - 119) <= 1 && odd->opaque, "down to one column");
    CHECK(!image_scale(im, 0, 5) && !image_scale(im, 1 << 20, 1 << 20) && !image_scale(NULL, 3, 3), "impossible sizes");
    image_free(half);
    image_free(more);
    image_free(same);
    image_free(odd);
    image_free(im);
}
static void bands(void) { // made side by side it is the same to the bit
    Image *im = image_new(613, 401);
    for (int i = 0; i < 613 * 401; i++) im->px[i] = next() | 0xFF000000u;
    static const int to[][2] = {{200, 133}, {612, 400}, {13, 401}, {900, 700}, {1, 1}};
    for (int k = 0; k < COUNT(to); k++) {
        Image *a = image_scale(im, to[k][0], to[k][1]), *b = image_new(to[k][0], to[k][1]);
        for (int i = 0; i < 16; i++) image_scale_rows(im, b, b->h * i / 16, b->h * (i + 1) / 16);
        CHECK(!memcmp(a->px, b->px, (size_t)a->w * (size_t)a->h * 4), "in bands to %d x %d", to[k][0], to[k][1]);
        image_free(a), image_free(b);
    }
    image_free(im);
}
static void hostile(void) {
    // Headers that promise far more than there is
    u8 png[60] = "\x89PNG\r\n\x1a\n\0\0\0\rIHDR\x7F\xFF\xFF\xFF\x7F\xFF\xFF\xFF\x08\x06";
    CHECK(!image_decode(png, sizeof png), "a PNG of 2^62 pixels");
    CHECK(!image_decode("GIF89a\xFF\xFF\xFF\xFF\0\0\0\0\0\0\0\0", 18), "an empty GIF of 65535 x 65535");
    CHECK(!image_decode("", 0) && !image_decode("hello, this is text", 19) && !image_decode("<html><body>no</body></html>", 28), "what is no picture");
    int w, h;
    CHECK(!image_size_of(png, sizeof png, &w, &h) && !image_size_of("", 0, &w, &h) && !image_size_of("<svg width='9", 13, &w, &h), "the size of what is no picture");
    static const char *const sizes[] = {"<svg viewBox='0 0 40 20'/>", "<svg width='50%' height='30'/>", "<?xml version='1.0'?><!DOCTYPE svg><svg height='9' viewBox='0 0 4 2' title='a>b'><g/></svg>", "<svg width='9000' height='90'/>", "<svg width='1e300' height='-3'/>", "<svg></svg>  "};
    for (int i = 0; i < COUNT(sizes); i++) { Image *im = svg_decode(sizes[i], strlen(sizes[i]), 0, 0); CHECK(sized(sizes[i], sizes[i], strlen(sizes[i]), im), "no size: %s", sizes[i]); image_free(im); }
    // References in circles, entities, scripts, addresses
    static const char *const svgs[] = {
        "<svg xmlns='http://www.w3.org/2000/svg' width='9' height='9'><g id='a'><use href='#a'/><use href='#a'/></g></svg>",
        "<svg width='9' height='9'><defs><g id='a'><use href='#b'/><use href='#b'/></g><g id='b'><use href='#a'/><use href='#a'/></g></defs><use href='#a'/></svg>",
        "<svg width='9' height='9'><pattern id='p' width='1' height='1'><rect width='9' height='9' fill='url(#p)'/></pattern><rect width='9' height='9' fill='url(#p)'/></svg>",
        "<svg width='9' height='9'><mask id='m'><rect mask='url(#m)' width='9' height='9'/></mask><rect mask='url(#m)' width='9' height='9'/></svg>",
        "<svg width='9' height='9'><clipPath id='c' clip-path='url(#c)'><use href='#c'/></clipPath><rect clip-path='url(#c)' width='9' height='9'/></svg>",
        "<svg width='9' height='9'><linearGradient id='g' href='#g'/><rect width='9' height='9' fill='url(#g)'/></svg>",
        "<svg width='9' height='9'><image href='file:///etc/passwd' width='9' height='9'/><image href='https://example.org/x.png' width='9' height='9'/><script>x</script></svg>",
        "<svg width='9' height='9'><path d='M0 0C1 0 9 1 9 9' stroke='red' stroke-width='9e9'/></svg>",
        "<svg width='9' height='9'><path d='M0 0L1e99 1e99 -1e99 5A1e9 1e-9 0 0 1 9 9C'/><path d='M0 0H9' stroke='red' stroke-width='1e30' stroke-dasharray='1e-30'/></svg>"};
    for (int i = 0; i < COUNT(svgs); i++) {
        double t = work_s();
        Image *im = svg_decode(svgs[i], strlen(svgs[i]), 0, 0);
        t = work_s() - t;
        CHECK(im && im->w == 9 && sized("svg", svgs[i], strlen(svgs[i]), im), "svg %d", i);
        CHECK(t < 2, "svg %d took %.1f s", i, t);
        image_free(im);
    }
    Image *im = svg_decode("<svg viewBox='0 0 40 20'><rect width='40' height='20' fill='#f00'/></svg>", 73, 100, 0);
    CHECK(im && im->w == 100 && im->h == 50 && im->px[25 * 100 + 50] == 0xFFFF0000u && im->opaque, "an SVG at a given width");
    image_free(im);
}
// Names in an SVG are found by a table: each in its place among thousands, of two alike the first, one that is not there not at all, and "a" is not "ab"
static void svg_names(void) {
    Buf b = {0};
    buf_str(&b, "<svg xmlns='http://www.w3.org/2000/svg' xmlns:xlink='http://www.w3.org/1999/xlink' width='40' height='10'><defs>");
    for (int i = 0; i < 3000; i++) buf_fmt(&b, "<rect id='n%d' width='10' height='10' fill='#%02x%02x40'/>", i, i & 255, i >> 8);
    buf_str(&b, "<rect id='n7' width='10' height='10' fill='#ffffff'/><rect id='' width='10' height='10' fill='#ffffff'/></defs>");
    buf_str(&b, "<use xlink:href='#n7'/><use x='10' xlink:href='#n2999'/><use x='20' xlink:href='#n'/><use x='30' xlink:href='#n29990'/></svg>");
    Image *im = image_decode(b.p, b.n);
    CHECK(im && im->w == 40 && im->h == 10, "an SVG with 3000 names");
    for (int i = 0; im && i < 4; i++) {
        static const u32 want[] = {0x070040, 0xb70b40, 0, 0};
        const u8 *p = (const u8 *)&im->px[5 * im->w + 5 + 10 * i];
        CHECK(i < 2 ? p[3] == 255 && (((u32)p[0] << 16 | (u32)p[1] << 8 | p[2]) == want[i] || ((u32)p[2] << 16 | (u32)p[1] << 8 | p[0]) == want[i]) : p[3] == 0, "name %d: %d %d %d %d", i, p[0], p[1], p[2], p[3]);
    }
    image_free(im);
    buf_free(&b);
}

int main(void) {
    svg_names();
    files();
    inflating();
    writing();
    scaling();
    bands();
    hostile();
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
