// Pictures: decoded to premultiplied ARGB.
#pragma once
#include "base/base.h"

typedef struct {
    int w, h;
    u32 *px;
    bool opaque;
    // Animations: frames follow each other in px, each w*h
    int frames;
    int *delay_ms;
    u64 id; // unique, for caches
    int held; // by so many more: each lets go of it with image_free
    u8 *file; size_t file_n; // of a photo: what it is as a file, once somebody has asked
    char *kept; // and where the one is kept that it came from (engine_photo)
    int of;     // the contact it came with
} Image;

// No file may hold a thread for long. Each decoder works within a budget that follows
// from the size of its input and of the picture (at most about two seconds), and shows
// what it has when that is used up. A thread can also be told to stop at once: while
// *flag is true (set it with __atomic_store_n), decoding, scaling and the pdf_ calls on
// this thread return within some milliseconds, with NULL or nothing. The flag has to
// live until image_cancel(NULL).
void image_cancel(const bool *flag);

Image *image_new(int w, int h);
void image_free(Image *im);
Image *image_hold(Image *im); // the same one again, for somebody else who will not paint into it. Any thread. NULL stays NULL
Image *image_decode(const void *p, size_t n); // by content, NULL if unknown or broken
bool image_size_of(const void *p, size_t n, int *w, int *h); // how large image_decode will make it, from the first bytes of the file alone. false: they do not tell
void image_size_fit(int *w, int *h, int most_w, int most_h, i64 most_area); // smaller, in proportion, until it fits; 0: as it is
Image *png_decode(const u8 *p, size_t n);
Image *jpeg_decode(const u8 *p, size_t n);
Image *gif_decode(const u8 *p, size_t n);
Image *bmp_decode(const u8 *p, size_t n);
Image *webp_decode(const u8 *p, size_t n);
Image *ico_decode(const u8 *p, size_t n); // the largest picture in it
Image *svg_decode(const char *s, size_t n, int w, int h); // w and h 0: the size it asks for; one 0: in proportion
Image *image_scale(const Image *im, int w, int h); // box filter down, bilinear up; all frames
void image_scale_rows(const Image *im, Image *o, int from, int to); // the same for one frame, these rows of o alone: bands may be made side by side
void jpeg_encode(const u32 *px, int w, int h, int stride_px, int quality, Buf *out); // on white where not opaque
// px as everywhere premultiplied
bool png_write(const char *path, const u32 *px, int w, int h, int stride_px);
void png_encode(const u32 *px, int w, int h, int stride_px, Buf *out);

// RFC 1950, 1951 and 1952
bool inflate_raw(const u8 *p, size_t n, Buf *out, size_t limit, size_t *used);
bool zlib_inflate(const u8 *p, size_t n, Buf *out, size_t limit);
bool gzip_inflate(const u8 *p, size_t n, Buf *out, size_t limit);
void zlib_deflate(const u8 *p, size_t n, Buf *out);
u32 crc32_of(const void *p, size_t n, u32 crc);
