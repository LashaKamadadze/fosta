// uses: base/base.c crypto/*.c pim/photo_keep.c pim/photo_place.c draw/image*.c draw/inflate.c draw/fill.c draw/path.c draw/svg*.c font/*.c
// A photo or a film is written anew from what shows it: the picture is the same, and nothing else is in it. The files were made with exiftool, ImageMagick and ffmpeg
// (tests/data/photo): Tbilisi, 41.7151 44.8271, taken with a "Testcam". Run from the project's directory
#include "crypto/crypto.h"
#include "draw/image.h"
#include "pim/photo.h"

static int bad, checks;
#define CHECK(x) (checks++, (x) ? 0 : (bad++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))

static Buf file(const char *name) {
    char path[200];
    Buf b = {0};
    snprintf(path, sizeof path, "tests/data/photo/%s", name);
    CHECK(read_file(path, &b) && b.n > 100);
    return b;
}
static bool has(const Buf *b, const char *s) { return b->n && memmem(b->p, b->n, s, strlen(s)) != NULL; }
static u32 seed = 1;
static u32 rnd(u32 n) { seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5; return n ? seed % n : 0; }
static void be(Buf *b, u64 v, int bytes) { for (int i = bytes; i--;) buf_ch(b, (char)(v >> 8 * i)); }
static void le(Buf *b, u64 v, int bytes) { for (int i = 0; i < bytes; i++) buf_ch(b, (char)(v >> 8 * i)); }
static size_t box(Buf *b, const char *name) { be(b, 0, 4), buf_str(b, name); return b->n - 8; }
static void box_end(Buf *b, size_t at) { const size_t n = b->n - at; for (int i = 0; i < 4; i++) b->p[at + (size_t)i] = (char)(n >> 8 * (3 - i)); }
static bool same_image(const Buf *a, const Buf *b) { // as our own readers see it; those of others: tests/app/photos_outside.sh
    Image *x = image_decode(a->p, a->n), *y = image_decode(b->p, b->n);
    const bool ok = x && y && x->w == y->w && x->h == y->h && !memcmp(x->px, y->px, (size_t)x->w * (size_t)x->h * 4);
    image_free(x), image_free(y);
    return ok;
}
static const char *const SAYS[] = {"GPS", "Tbilisi", "Lantern", "41.7151", "44.8271", "Testcam", "2026", "Hello", "Ana", "Keepme", "photoshop", "rdf:", "exif:"};
static bool bare(const Buf *b) { for (int i = 0; i < COUNT(SAYS); i++) if (has(b, SAYS[i])) { printf("%s is in it\n", SAYS[i]); return false; } return true; }

// ── The samples ─────────────────────────────────────────────────
static const char *const shown[] = {"little.jpg", "big.jpg", "city.jpg", "part.png", "text.png", "city.png", "part.webp", "still.gif"}; // those that we can draw
static const char *const others[] = {"page.tif", "still.avif", "still.heic", "film.mp4", "film.mov", "film.3gp", "drone.mp4", "still.jxl", "packed.jxl", "still.jp2"};
static const char *const unknown[] = {"still.psd", "film.mkv", "camera.mts"};
static void sample(const char *name, bool drawn) {
    Buf was = file(name), out = {0}, twice = {0};
    CHECK(photo_bare(was.p, was.n, NULL) == PHOTO_PLACE);
    CHECK(photo_bare(was.p, was.n, &out) == PHOTO_PLACE && out.n && out.n < was.n);
    if (!CHECK(bare(&out)) && drawn) CHECK(same_image(&was, &out));
    CHECK(photo_bare(out.p, out.n, &twice) == PHOTO_CLEAN && twice.n == out.n && !memcmp(twice.p, out.p, out.n)); // once more there is nothing to leave out
    buf_free(&was), buf_free(&out), buf_free(&twice);
}
static void samples(void) {
    for (int i = 0; i < COUNT(shown); i++) sample(shown[i], true);
    for (int i = 0; i < COUNT(others); i++) sample(others[i], false);
    for (int i = 0; i < COUNT(unknown); i++) { Buf b = file(unknown[i]), out = {0}; CHECK(photo_bare(b.p, b.n, &out) == PHOTO_UNSURE && !out.n); buf_free(&b); }
    Buf b = file("nowhere.jpg"), out = {0}; // a camera wrote into it, but not where
    CHECK(photo_bare(b.p, b.n, &out) == PHOTO_DETAILS && bare(&out) && same_image(&b, &out));
    buf_free(&b), buf_free(&out);
    static const struct { const char *is; int n; PhotoIs as; } heads[] = {{"just some words, and exif:GPSLatitude=\"41\" in them", 50, PHOTO_NONE}, {"%PDF-1.7 a document that has its own ways", 40, PHOTO_NONE}, {"PK\3\4 an archive with who knows what in it", 40, PHOTO_NONE},
        {"%!PS-Adobe-3.0 a document for the printer", 40, PHOTO_NONE}, {"RIFF\x20\0\0\0WAVEfmt a sound, and no picture", 40, PHOTO_NONE}, {"%!PS-Adobe-3.0 EPSF-3.0 a drawing of it", 38, PHOTO_UNSURE}, {"FLIF and what follows, whatever it is", 36, PHOTO_UNSURE},
        {"\x30\x26\xB2\x75\x8E\x66\xCF\x11 a film of another house", 32, PHOTO_UNSURE}, {"RIFF\x20\0\0\0AVI LIST a film of long ago", 36, PHOTO_UNSURE}, {"FUJIFILMCCD-RAW 0201 from a camera", 34, PHOTO_UNSURE}, {"II*\0\x08\0\0\0CR\2\0 from another", 24, PHOTO_UNSURE},
        {"<svg xmlns=\"x\"><image href=\"data:image/jpeg;base64,AAAA\"/></svg>", 64, PHOTO_UNSURE}, {"<svg xmlns=\"x\"><path d=\"M0 0h9v9z\"/></svg>", 42, PHOTO_NONE}, {"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">", 36, PHOTO_UNSURE}};
    for (int i = 0; i < COUNT(heads); i++) { const PhotoIs is = photo_bare(heads[i].is, (size_t)heads[i].n, &out); if (is != heads[i].as) printf("head %d: %d\n", i, is); CHECK(is == heads[i].as && !out.n); }
}

// ── What the validators found: none of it hangs on finding anything any more ─
static void put_tag(Buf *b, u32 tag, u32 type, u32 n, u32 v) { le(b, tag, 2), le(b, type, 2), le(b, n, 4), le(b, v, 4); }
static Buf gray(const char *pixels, u32 n, const char *xmp) { // a TIFF of one line in shades of gray, without any packing, and with words about it
    Buf b = {0};
    const u32 pages = 8 + n + (n & 1), words = xmp ? (u32)strlen(xmp) : 0;
    buf_add(&b, "II*\0", 4), le(&b, pages, 4), buf_add(&b, pixels, n);
    if (n & 1) buf_ch(&b, 0);
    le(&b, xmp ? 9 : 8, 2), put_tag(&b, 256, 4, 1, n), put_tag(&b, 257, 4, 1, 1), put_tag(&b, 258, 3, 1, 8), put_tag(&b, 259, 3, 1, 1), put_tag(&b, 262, 3, 1, 1), put_tag(&b, 273, 4, 1, 8), put_tag(&b, 278, 4, 1, 1), put_tag(&b, 279, 4, 1, n);
    if (xmp) put_tag(&b, 700, 1, words, pages + 2 + 9 * 12 + 4);
    le(&b, 0, 4);
    if (xmp) buf_str(&b, xmp);
    return b;
}
static void in_the_pixels(void) { // (5) what looks like a place among the pixels is a picture of something
    static const char pixels[] = "\x10\x20 x:City=\"Tbilisi\" exif:GPSLatitude=\"41,43N\" +41.7151+044.8271/ GPS5l\x14\0\1 \x1C\2\x5A\0\7Tbilisi and more pixels";
    Buf b = gray(pixels, sizeof pixels - 1, NULL), out = {0};
    CHECK(photo_bare(b.p, b.n, &out) == PHOTO_CLEAN && out.n && !memcmp(out.p + 8, pixels, sizeof pixels - 1));
    buf_free(&b), buf_free(&out);
    // (4) written in a way that nobody expects: a tab before the sign
    b = gray("0123456789", 10, "<rdf:Description exif:GPSLatitude=\"41,43N\" exif:GPSLongitude\t=\"44,49E\" x:CITY\n=\n'Tbilisi'/>");
    CHECK(photo_bare(b.p, b.n, &out) == PHOTO_PLACE && !has(&out, "GPS") && !has(&out, "44,49") && !has(&out, "Tbilisi") && has(&out, "0123456789"));
    buf_free(&b), buf_free(&out);
}
static size_t page(Buf *b, u64 next, bool place, u32 pixel) { // a page of a TIFF: one pixel, and the way to a place
    const size_t at = b->n;
    le(b, place ? 9 : 8, 2), put_tag(b, 256, 3, 1, 1), put_tag(b, 257, 3, 1, 1), put_tag(b, 258, 3, 1, 8), put_tag(b, 259, 3, 1, 1), put_tag(b, 262, 3, 1, 1), put_tag(b, 273, 4, 1, 4), put_tag(b, 278, 3, 1, 1), put_tag(b, 279, 4, 1, pixel);
    if (place) put_tag(b, 0x8825, 4, 1, (u32)at + 2 + 108 + 4);
    le(b, next, 4);
    if (place) le(b, 1, 2), put_tag(b, 2, 5, 1, (u32)at + 114 + 18), le(b, 0, 4), le(b, 4171, 4), le(b, 100, 4);
    return at;
}
static void many_pages(void) { // (3) 65 pages, and the last one says it too; 3,000; a circle; more than anybody sends
    for (int k = 0; k < 4; k++) {
        const int n = k == 0 ? 65 : k == 1 ? 3000 : k == 2 ? 3 : 5100;
        Buf b = {0}, out = {0};
        buf_str(&b, "II"), le(&b, 42, 2), le(&b, 8, 4);
        for (int i = 0; i < n; i++) { const bool place = !i || i == n - 1; page(&b, i < n - 1 ? b.n + (place ? 140 : 102) : k == 2 ? 8 : 0, place, 1); }
        const PhotoIs is = photo_bare(b.p, b.n, &out);
        CHECK(k < 2 ? is == PHOTO_PLACE && out.n && !memmem(out.p, out.n, "\x4B\x10\0\0", 4) : is == PHOTO_UNSURE && !out.n);
        buf_free(&b), buf_free(&out);
    }
    for (int n = 2; n < 4500; n = n * 5 / 2 + 1) { // only the last one says it
        Buf b = {0}, out = {0};
        buf_str(&b, "II"), le(&b, 42, 2), le(&b, 8, 4);
        for (int i = 0; i < n; i++) page(&b, i < n - 1 ? b.n + 102 : 0, i == n - 1, 1);
        CHECK(photo_bare(b.p, b.n, &out) == PHOTO_PLACE && out.n && !memmem(out.p, out.n, "\x4B\x10\0\0", 4));
        buf_free(&b), buf_free(&out);
    }
}
static void over_each_other(void) { // pieces that all lie at the same place: gigabytes of a few bytes
    Buf b = {0}, out = {0};
    const u32 many = 5000, size = 5000;
    buf_add(&b, "II*\0", 4), le(&b, 8 + size + 8 * many, 4);
    for (u32 i = 0; i < size; i++) buf_ch(&b, 1);
    for (u32 i = 0; i < 2 * many; i++) le(&b, i < many ? 8 : size, 4);
    le(&b, 8, 2), put_tag(&b, 256, 4, 1, size), put_tag(&b, 257, 4, 1, many), put_tag(&b, 258, 3, 1, 8), put_tag(&b, 259, 3, 1, 1), put_tag(&b, 262, 3, 1, 1), put_tag(&b, 273, 4, many, 8 + size), put_tag(&b, 278, 4, 1, 1), put_tag(&b, 279, 4, many, 8 + size + 4 * many), le(&b, 0, 4);
    CHECK(photo_bare(b.p, b.n, &out) == PHOTO_UNSURE && !out.n);
    buf_free(&b), buf_free(&out);
}
static size_t entry(Buf *b, const char *name) { const size_t at = box(b, name); be(b, 1, 8); for (int i = 0; i < 16; i++) buf_ch(b, 0); be(b, 16, 2), be(b, 16, 2); for (int i = 0; i < 46; i++) buf_ch(b, 0); be(b, 24, 2), be(b, 0xFFFF, 2); return at; }
typedef enum { FRAMES, DATA } Of;
static void track(Buf *b, Of of, const char *kind, u32 where, u32 size) { // one sample
    const size_t trak = box(b, "trak");
    size_t x = box(b, "tkhd"); for (int i = 0; i < 21; i++) be(b, i == 1 || i == 2 ? 0xE4A1B2C3 : i == 3, 4); // the second and the third: when it was made and changed
    box_end(b, x);
    const size_t mdia = box(b, "mdia");
    x = box(b, "mdhd"), be(b, 0, 4), be(b, 0xE4A1B2C3, 4), be(b, 0xE4A1B2C3, 4), be(b, 1000, 4), be(b, 1000, 4), be(b, 0, 4), box_end(b, x);
    x = box(b, "hdlr"), be(b, 0, 8), buf_str(b, of == FRAMES ? "vide" : !strcmp(kind, "text") ? "text" : "meta"), be(b, 0, 8), be(b, 0, 4), buf_str(b, "Tbilisi"), be(b, 0, 1), box_end(b, x);
    const size_t minf = box(b, "minf");
    x = box(b, of == FRAMES ? "vmhd" : "nmhd"), be(b, 0, of == FRAMES ? 8 : 4), be(b, 0, of == FRAMES ? 4 : 0), box_end(b, x);
    const size_t stbl = box(b, "stbl"), stsd = box(b, "stsd");
    be(b, 0, 4), be(b, 1, 4);
    if (of == FRAMES) x = entry(b, kind), box_end(b, x); else x = box(b, kind), be(b, 0, 8), box_end(b, x);
    box_end(b, stsd);
    x = box(b, "stts"), be(b, 0, 4), be(b, 1, 4), be(b, 1, 4), be(b, 1000, 4), box_end(b, x);
    x = box(b, "stsc"), be(b, 0, 4), be(b, 1, 4), be(b, 1, 4), be(b, 1, 4), be(b, 1, 4), box_end(b, x);
    x = box(b, "stsz"), be(b, 0, 8), be(b, 1, 4), be(b, size, 4), box_end(b, x);
    x = box(b, "stco"), be(b, 0, 4), be(b, 1, 4), be(b, where, 4), box_end(b, x), box_end(b, stbl), box_end(b, minf), box_end(b, mdia), box_end(b, trak);
}
static void made_films(void) { // (1, 6) whatever a track of data is called, and in whatever order the words about a film stand
    static const char *const kinds[] = {"camm", "djmd", "mebx", "rtmd", "gpmd", "text", "xyz1", "\xFF\xFF\xFF\xFF"};
    for (int k = 0; k < COUNT(kinds); k++) for (int order = 0; order < 2; order++) {
        Buf b = {0}, out = {0};
        size_t x = box(&b, "ftyp"); buf_str(&b, "isom"), be(&b, 0, 4), box_end(&b, x);
        x = box(&b, "mdat");
        buf_str(&b, "Tbilisi in a gap ");
        const u32 data = (u32)b.n; buf_str(&b, "secret-numbers");
        const u32 frame = (u32)b.n; buf_str(&b, "one-frame"), box_end(&b, x);
        x = box(&b, "moov");
        size_t m = box(&b, "mvhd"); be(&b, 0, 4), be(&b, 0xE4A1B2C3, 8), be(&b, 1000, 4), be(&b, 1000, 4); for (int i = 0; i < 20; i++) be(&b, i == 19 ? 3 : 0, 4); box_end(&b, m);
        if (order) track(&b, DATA, kinds[k], data, 14);
        track(&b, FRAMES, "h263", frame, 9);
        if (!order) track(&b, DATA, kinds[k], data, 14);
        m = box(&b, "udta"); { size_t q = box(&b, "\xA9xyz"); be(&b, 18, 2), be(&b, 0x15C7, 2), buf_str(&b, "+41.7151+044.8271/"), box_end(&b, q); } box_end(&b, m);
        m = box(&b, "meta"); // the value stands before the name that says what it is
        { size_t q = box(&b, "ilst"), i = box(&b, "\0\0\0\1"); be(&b, 0, 0), b.n = i + 4, be(&b, 1, 4); const size_t d = box(&b, "data"); be(&b, 1, 4), be(&b, 0, 4), buf_str(&b, "Tbilisi"), box_end(&b, d), box_end(&b, i), box_end(&b, q);
          q = box(&b, "keys"), be(&b, 0, 4), be(&b, 1, 4), i = box(&b, "mdta"), buf_str(&b, "com.apple.quicktime.location.name"), box_end(&b, i), box_end(&b, q); }
        box_end(&b, m), box_end(&b, x);
        const PhotoIs is = photo_bare(b.p, b.n, &out);
        CHECK(is == PHOTO_PLACE && has(&out, "one-frame") && has(&out, "h263") && !has(&out, "secret") && !has(&out, "Tbilisi") && !has(&out, "location") && !has(&out, "41.7") && !memmem(out.p, out.n, "\xE4\xA1\xB2\xC3", 4) && !(k < 7 && has(&out, kinds[k])));
        buf_free(&b), buf_free(&out);
    }
}
static void unit(Buf *b, const char *p, size_t n) { be(b, n, 4), buf_add(b, p, n); }
static void in_the_stream(void) { // a camcorder's place among the pictures themselves: messages that nobody needs to show them
    for (int k = 0; k < 2; k++) {
        Buf b = {0}, out = {0}, frame = {0};
        unit(&frame, k ? "\x4E\x01\5\x12words of the camera" : "\6\5\x12words of the camera\x80", k ? 22 : 22), unit(&frame, k ? "\x4E\x01\1\1\x10\x80" : "\6\1\1\x10\x80", k ? 6 : 5), unit(&frame, k ? "\x26\x01picture" : "\x65picture", k ? 9 : 8);
        size_t x = box(&b, "ftyp"); buf_str(&b, "isom"), be(&b, 0, 4), box_end(&b, x);
        x = box(&b, "mdat"); const u32 at = (u32)b.n; buf_add(&b, frame.p, frame.n), box_end(&b, x);
        x = box(&b, "moov"); size_t m = box(&b, "mvhd"); for (int i = 0; i < 25; i++) be(&b, 0, 4); box_end(&b, m);
        track(&b, FRAMES, k ? "hvc1" : "avc1", at, (u32)frame.n), box_end(&b, x);
        // the entry needs to say how the stream is made: put it in behind its head, and make all around it longer
        Buf set = {0};
        m = box(&set, k ? "hvcC" : "avcC");
        if (k) { for (int i = 0; i < 21; i++) buf_ch(&set, (char)(i == 0)); buf_ch(&set, 3), buf_ch(&set, 0); } else buf_add(&set, "\1\x42\0\x1E\xFF\xE0\0", 7);
        box_end(&set, m);
        const char *e = memmem(b.p, b.n, k ? "hvc1" : "avc1", 4);
        const size_t in = (size_t)(e - b.p) + 4 + 78;
        Buf all = {0};
        buf_add(&all, b.p, in), buf_add(&all, set.p, set.n), buf_add(&all, b.p + in, b.n - in);
        static const char *const around[] = {"moov", "trak", "mdia", "minf", "stbl", "stsd"};
        for (int i = 0; i <= COUNT(around); i++) { u8 *q = (u8 *)memmem(all.p, all.n, i < COUNT(around) ? around[i] : k ? "hvc1" : "avc1", 4) - 4; const u32 n = ((u32)q[0] << 24 | (u32)q[1] << 16 | (u32)q[2] << 8 | q[3]) + (u32)set.n; for (int s = 0; s < 4; s++) q[s] = (u8)(n >> 8 * (3 - s)); }
        const PhotoIs is = photo_bare(all.p, all.n, &out);
        CHECK(is >= PHOTO_DETAILS && out.n && has(&out, "picture") && !has(&out, "words of")); // it stands nowhere else: it is said
        CHECK(memmem(out.p, out.n, k ? "\0\0\0\6\x4E\x01\1" : "\0\0\0\5\6\1", k ? 7 : 6)); // the one about time stays
        buf_free(&b), buf_free(&out), buf_free(&frame), buf_free(&set), buf_free(&all);
    }
}
static void turned(void) { // how the camera was held is all that is written anew of Exif
    for (int k = 1; k <= 8; k++) for (int kind = 0; kind < 3; kind++) {
        Image im = {.w = 7, .h = 5};
        u32 px[35];
        for (int i = 0; i < 35; i++) px[i] = 0xFF000000u | rnd(0xFFFFFF);
        im.px = px;
        Buf made = {0}, b = {0}, out = {0}, exif = {0};
        buf_add(&exif, "MM\0*\0\0\0\x08\0\2", 10), be(&exif, 0x10F, 2), be(&exif, 2, 2), be(&exif, 8, 4), be(&exif, 38, 4), be(&exif, 0x112, 2), be(&exif, 3, 2), be(&exif, 1, 4), be(&exif, (u64)k, 2), be(&exif, 0, 2), be(&exif, 0, 4), buf_add(&exif, "Testcam", 8);
        if (kind == 0) {
            jpeg_encode(im.px, 7, 5, 7, 90, &made);
            buf_add(&b, made.p, 2), buf_add(&b, "\xFF\xE1", 2), be(&b, 8 + exif.n, 2), buf_add(&b, "Exif\0\0", 6), buf_add(&b, exif.p, exif.n), buf_add(&b, made.p + 2, made.n - 2);
        } else if (kind == 1) {
            png_encode(im.px, 7, 5, 7, &made);
            buf_add(&b, made.p, 33), be(&b, exif.n, 4);
            const size_t at = b.n;
            buf_str(&b, "eXIf"), buf_add(&b, exif.p, exif.n), be(&b, crc32_of(b.p + at, b.n - at, 0), 4), buf_add(&b, made.p + 33, made.n - 33);
        } else { Buf t = gray("0123456", 7, NULL); buf_add(&b, t.p, t.n); buf_free(&t); }
        CHECK(photo_bare(b.p, b.n, &out) == (kind < 2 ? PHOTO_DETAILS : PHOTO_CLEAN) && !has(&out, "Testcam"));
        const char *t = out.n ? memmem(out.p, out.n, "II*\0", 4) : NULL;
        CHECK(kind == 2 || (k == 1 ? !t : t && photo_turned((const u8 *)t, out.n - (size_t)(t - out.p)) == k));
        if (kind < 2) CHECK(same_image(&b, &out));
        buf_free(&made), buf_free(&b), buf_free(&out), buf_free(&exif);
    }
}
static void in_text(void) { // one reader for all addresses: capitals, parameters, spaces, percent signs, line ends (signatures and templates)
    const Buf little = file("little.jpg");
    Buf code = {0}, lines = {0}, percent = {0};
    base64_encode(little.p, little.n, false, &code);
    for (size_t i = 0; i < code.n; i++) { buf_ch(&lines, code.p[i]); if (i % 76 == 75) buf_str(&lines, "\r\n"); if (strchr("+/=", code.p[i])) buf_fmt(&percent, "%%%02X", (u8)code.p[i]); else buf_ch(&percent, code.p[i]); }
    for (int way = 0; way < 9; way++) {
        Buf b = {0}, raw = {0};
        for (size_t i = 0; i < little.n; i++) buf_fmt(&raw, "%%%02x", (u8)little.p[i]);
        buf_str(&b, "<p>City: Kutaisi</p>");
        if (way == 0) buf_str(&b, "<img src=\"DATA:IMAGE/JPEG;BASE64,"), buf_add(&b, code.p, code.n), buf_str(&b, "\">");
        if (way == 1) buf_str(&b, "<img src='data:image/jpeg;name=a.jpg;charset=\"x\";base64,"), b.p[b.n - 14] = 'x', buf_add(&b, code.p, code.n), buf_str(&b, "'>");
        if (way == 2) buf_str(&b, "<img src=\"data: image/jpeg ; base64 ,"), buf_add(&b, code.p, code.n), buf_str(&b, "\">");
        if (way == 3) buf_str(&b, "<img src=\"data:image/jpeg;base64,"), buf_add(&b, percent.p, percent.n), buf_str(&b, "\">");
        if (way == 4) buf_str(&b, "<img src=\"data:image/jpeg;base64,"), buf_add(&b, lines.p, lines.n), buf_str(&b, "\">");
        if (way == 5) buf_str(&b, "<img src=\"data:image/jpeg,"), buf_add(&b, raw.p, raw.n), buf_str(&b, "\">");
        if (way == 6) buf_str(&b, "<img src=data:image/jpeg;base64,"), buf_add(&b, code.p, code.n), buf_str(&b, ">");
        if (way == 7) buf_str(&b, "<p style=\"background:url(data:image/jpeg;base64,"), buf_add(&b, code.p, code.n), buf_str(&b, ")\">x</p>");
        if (way == 8) buf_str(&b, "<img src=\"data:application/octet-stream;base64,"), buf_add(&b, code.p, code.n), buf_str(&b, "\">"); // by its bytes, not by what it is called
        buf_str(&b, "<p>exif:GPSLatitude=\"41\"</p>");
        photo_places_in_text(&b);
        const char *at = b.n ? strcasestr(b.p, "data:") : NULL;
        char type[48];
        Buf in = {0};
        const bool ok = at && data_url(at, data_url_end(at, strlen(at), at[-1]), type, &in) && bare(&in) && same_image(&little, &in) && has(&b, "<p>City: Kutaisi</p>") && has(&b, "<p>exif:GPSLatitude=\"41\"</p>");
        if (!ok) printf("way %d: %.90s\n", way, at ? at : "none");
        CHECK(ok);
        buf_free(&b), buf_free(&raw), buf_free(&in);
    }
    buf_free(&code), buf_free(&lines), buf_free(&percent), buf_free(&(Buf){.p = little.p, .n = little.n, .cap = little.cap});
}

// ── By chance ───────────────────────────────────────────────────
static void noise(Buf *b, size_t n) { static const char *const say[] = {"Tbilisi", "exif:GPSLatitude=\"41\"", "II*\0", "Exif", "+41.7151+044.8271/"}; while (n--) if (rnd(20)) buf_ch(b, (char)rnd(256)); else buf_str(b, say[rnd(5)]); }
static void random_photos(void) { // a picture of our own, and anything at all between its parts: the picture comes out the same, and nothing of the rest
    for (int i = 0; i < 4000; i++) {
        const int w = 1 + (int)rnd(40), h = 1 + (int)rnd(40), kind = (int)rnd(2);
        u32 *px = xmalloc((size_t)w * (size_t)h * 4);
        for (int k = 0; k < w * h; k++) px[k] = (kind ? rnd(256) << 24 : 0xFF000000u) | rnd(0x1000000);
        Buf made = {0}, b = {0}, out = {0}, twice = {0}, junk = {0};
        if (kind) png_encode(px, w, h, w, &made); else jpeg_encode(px, w, h, w, 30 + (int)rnd(70), &made);
        size_t at = kind ? 33 : 2;
        buf_add(&b, made.p, at);
        bool some = false;
        for (int parts = (int)rnd(5); parts-- > 0;) {
            static const char *const names[] = {"eXIf", "tEXt", "iTXt", "zTXt", "tIME", "prVt", "caBX"};
            junk.n = 0, noise(&junk, rnd(200)), some = true;
            if (kind) { const size_t from = b.n + 4; be(&b, junk.n, 4), buf_str(&b, names[rnd(COUNT(names))]), buf_add(&b, junk.p, junk.n), be(&b, crc32_of(b.p + from, b.n - from, 0), 4); }
            else { buf_ch(&b, (char)0xFF), buf_ch(&b, (char)(rnd(6) ? 0xE1 + rnd(13) : 0xFE)), be(&b, junk.n + 2, 2), buf_add(&b, junk.p, junk.n); }
        }
        buf_add(&b, made.p + at, made.n - at);
        if (rnd(2)) junk.n = 0, noise(&junk, 1 + rnd(300)), buf_add(&b, junk.p, junk.n), some = true;
        const PhotoIs is = photo_bare(b.p, b.n, &out);
        CHECK((some ? is >= PHOTO_DETAILS : is == PHOTO_CLEAN) && out.n && same_image(&made, &out));
        CHECK(photo_bare(out.p, out.n, &twice) == PHOTO_CLEAN && twice.n == out.n && !memcmp(twice.p, out.p, out.n));
        free(px), buf_free(&made), buf_free(&b), buf_free(&out), buf_free(&twice), buf_free(&junk);
    }
}
static void damaged(const char *name, int rounds, bool drawn) { // nothing outside of it is read (SAN=1), and what comes out of it is clean and, where it can be drawn, the same picture
    Buf was = file(name);
    for (int i = 0; i < rounds; i++) {
        const size_t n = rnd(4) ? was.n : rnd((u32)was.n);
        Buf b = {.p = xmalloc(n + 1), .n = n, .cap = n + 1}, out = {0}, twice = {0};
        memcpy(b.p, was.p, n);
        b.p[n] = 0;
        for (u32 k = rnd(8); k-- && n;) b.p[rnd(rnd(2) ? MIN((u32)n, 700) : (u32)n)] = (char)(rnd(3) ? rnd(256) : rnd(2) ? 255 : 0);
        const PhotoIs is = photo_bare(b.p, b.n, i & 1 ? &out : NULL);
        CHECK(is >= PHOTO_CLEAN ? !(i & 1) || out.n : !out.n);
        if (out.n) { const PhotoIs again = photo_bare(out.p, out.n, &twice); CHECK(again == PHOTO_CLEAN); if (again != PHOTO_CLEAN && getenv("KEEP")) { char path[200]; snprintf(path, sizeof path, "%s/%d-%d-%s", getenv("KEEP"), i, again, name); write_file(path, b.p, b.n, 0600); } }
        if (out.n > n + 64) printf("%s round %d: %zu of %zu\n", name, i, out.n, n);
        CHECK(out.n <= n + 64); // nothing is made up
        if (out.n && drawn) { Image *x = image_decode(b.p, b.n); if (x) CHECK(same_image(&b, &out)); if (x && !same_image(&b, &out) && getenv("KEEP")) { char path[200]; snprintf(path, sizeof path, "%s/%d-%s", getenv("KEEP"), i, name); write_file(path, b.p, b.n, 0600); } image_free(x); }
        photo_signed(b.p, b.n);
        buf_free(&b), buf_free(&out), buf_free(&twice);
    }
    buf_free(&was);
}
int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "write")) { // IN OUT, for tests/app/photos_outside.sh
        static const char *const words[] = {"none", "unsure", "clean", "details", "place"};
        Buf b = {0}, out = {0};
        const PhotoIs is = read_file(argv[2], &b) ? photo_bare(b.p, b.n, &out) : PHOTO_NONE;
        puts(words[is]);
        const bool bad_ = out.n && !write_file(argv[3], out.p, out.n, 0600);
        buf_free(&b), buf_free(&out);
        return bad_;
    }
    if (argc > 1) { damaged(argv[1], argc > 2 ? atoi(argv[2]) : 20000, argc > 3); printf("photo %s: %d checks, %d bad\n", argv[1], checks, bad); return bad != 0; }
    samples(), in_the_pixels(), many_pages(), over_each_other(), made_films(), in_the_stream(), turned(), in_text(), random_photos();
    const Buf little = file("little.jpg"); // with Content Credentials it carries a signature
    Buf b = {0};
    buf_add(&b, little.p, little.n);
    CHECK(!photo_signed(b.p, b.n));
    buf_add(&b, "jumd\0\x11\0\x10\x80\0\0\xaa\0\x38\x9b\x71\x03" "c2pa", 21);
    CHECK(photo_signed(b.p, b.n));
    CHECK(photo_signed("\0\0\0\x0CJXL \r\n\x87\n\0\0\0\x0E" "brobjumb..", 26) && !photo_signed("\0\0\0\x0CJXL \r\n\x87\n\0\0\0\x0E" "brobExif..", 26));
    buf_free(&b), buf_free(&(Buf){.p = little.p, .n = little.n, .cap = little.cap});
    for (int i = 0; i < COUNT(shown); i++) damaged(shown[i], 20000, true);
    for (int i = 0; i < COUNT(others); i++) damaged(others[i], 20000, false);
    for (int i = 0; i < COUNT(unknown); i++) damaged(unknown[i], 2000, false);
    printf("photo: %d checks, %d bad\n", checks, bad);
    return bad != 0;
}
