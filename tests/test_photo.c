// uses: base/base.c pim/photo_place.c draw/image*.c draw/inflate.c draw/fill.c draw/path.c draw/svg*.c font/*.c
// Where a photo was taken goes out of it, and nothing else. The files were made with exiftool and ImageMagick (tests/data/photo): Tbilisi, 41.7151 44.8271.
// Run from the project's directory
#include "pim/pim.h"

static int bad, checks;
#define CHECK(x) (checks++, (x) ? 0 : (bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))

static Buf file(const char *name) {
    char path[200];
    Buf b = {0};
    snprintf(path, sizeof path, "tests/data/photo/%s", name);
    CHECK(read_file(path, &b) && b.n > 100);
    return b;
}
static bool has(const Buf *b, const char *s) { return memmem(b->p, b->n, s, strlen(s)) != NULL; }
static bool same_picture(const Buf *a, const Buf *b) {
    Image *x = image_decode(a->p, a->n), *y = image_decode(b->p, b->n);
    const bool ok = x && y && x->w == y->w && x->h == y->h && !memcmp(x->px, y->px, (size_t)x->w * (size_t)x->h * 4);
    image_free(x), image_free(y);
    return ok;
}
static void taken_out(const char *name, bool same_length) {
    Buf was = file(name), b = {0};
    buf_add(&b, was.p, was.n);
    CHECK(photo_place_out(&b, true) == PHOTO_PLACE_THERE && b.n == was.n && !memcmp(b.p, was.p, b.n)); // only looked at
    CHECK(photo_place_out(&b, false) == PHOTO_PLACE_GONE);
    CHECK(photo_place_out(&b, true) == PHOTO_NOWHERE);
    CHECK(same_length ? b.n == was.n : b.n < was.n);
    CHECK(same_picture(&was, &b));
    CHECK(!has(&b, "GPSL") && !has(&b, "2026:05:01"));
    if (same_length) CHECK(has(&b, "Testcam") && has(&was, "Hello") == has(&b, "Hello") && has(&was, "Ana") == has(&b, "Ana"));
    Buf twice = {0};
    buf_add(&twice, b.p, b.n);
    CHECK(photo_place_out(&twice, false) == PHOTO_NOWHERE && twice.n == b.n && !memcmp(twice.p, b.p, b.n));
    buf_free(&twice), buf_free(&b), buf_free(&was);
}
static void left_alone(const Buf *was) {
    Buf b = {0};
    buf_add(&b, was->p, was->n);
    CHECK(photo_place_out(&b, false) == PHOTO_NOWHERE && b.n == was->n && !memcmp(b.p, was->p, b.n));
    buf_free(&b);
}
static u32 seed = 1;
static u32 rnd(u32 n) { seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5; return seed % n; }
static void damaged(const char *name) { // it may be found or not, but nothing outside of the file is touched (SAN=1)
    Buf was = file(name);
    for (int i = 0; i < 20000; i++) {
        const size_t n = rnd(4) ? was.n : rnd((u32)was.n);
        Buf b = {.p = xmalloc(n + 1), .n = n, .cap = n + 1};
        memcpy(b.p, was.p, n);
        b.p[n] = 0;
        for (u32 k = rnd(8); k-- && n;) b.p[rnd(rnd(2) ? MIN((u32)n, 700) : (u32)n)] = (char)(rnd(3) ? rnd(256) : rnd(2) ? 255 : 0);
        photo_place_out(&b, i & 1);
        CHECK(b.n <= n);
        photo_signed(b.p, b.n);
        buf_free(&b);
    }
    buf_free(&was);
}
int main(void) {
    taken_out("little.jpg", true);
    taken_out("big.jpg", true);
    taken_out("part.png", true);
    taken_out("part.webp", true);
    taken_out("text.png", false); // ImageMagick writes what a JPEG had as text into a PNG
    Buf none = file("nowhere.jpg"), little = file("little.jpg"), big = file("big.jpg"), both = {0};
    left_alone(&none);
    left_alone(&(Buf){.p = (char *)"exif:GPSLatitude=\"41,42N\" is what I wrote", .n = 42}); // a text is no photo
    // Two pictures in one file, as telephones make them, and a second of film behind them
    buf_add(&both, little.p, little.n), buf_add(&both, big.p, big.n);
    static const char film[] = "\0\0\0\x1e\xa9xyz\0\x12\x15\xc7+41.7151+044.8271/";
    buf_add(&both, film, sizeof film - 1);
    CHECK(photo_place_out(&both, false) == PHOTO_PLACE_GONE && !has(&both, "41.7151") && !has(&both, "GPSL") && both.n == little.n + big.n + sizeof film - 1);
    // With Content Credentials it carries a signature
    CHECK(!photo_signed(little.p, little.n));
    buf_add(&little, "jumd\0\x11\0\x10\x80\0\0\xaa\0\x38\x9b\x71\x03" "c2pa", 21);
    CHECK(photo_signed(little.p, little.n));
    buf_free(&both), buf_free(&none), buf_free(&little), buf_free(&big);
    static const char *const all[] = {"little.jpg", "big.jpg", "part.png", "text.png", "part.webp"};
    for (int i = 0; i < COUNT(all); i++) damaged(all[i]);
    printf("photo: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
