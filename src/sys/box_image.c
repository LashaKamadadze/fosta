// Foreign pictures: decoded in a box and made smaller there; what comes back is checked here. See sys/box.h.
#include "draw/image_box.h"
#include "draw/image_priv.h"
#include "sys/box.h"

typedef struct { i64 most_area; i32 most_w, most_h; u32 first; } Ask;
typedef struct { i32 w, h, frames, opaque, delays, was_w, was_h, rounds; } Head; // then the delays, one for each frame or none, then the pixels
enum { SLOWEST = 3600000, SECONDS = 15 }; // the decoders stop after two seconds of work, but the machine may be busy

// ── In the box ──────────────────────────────────────────────────
int image_rounds_of(const u8 *p, size_t n) {
    const u8 *at;
    if (n > 12 && !memcmp(p, "GIF8", 4)) { // written once, it means one round more than it says, as in browsers
        at = memmem(p, n, "NETSCAPE2.0\3\1", 13);
        int more = at && at + 15 <= p + n ? at[13] | at[14] << 8 : -1;
        return more < 0 ? 1 : more ? more + 1 : -1;
    }
    at = n > 12 && !memcmp(p, "RIFF", 4) ? memmem(p, n, "ANIM\6\0\0\0", 8) : NULL;
    int all = at && at + 14 <= p + n ? at[12] | at[13] << 8 : 0;
    return all ? all : -1;
}
void image_to_box(const Image *im, int was_w, int was_h, int rounds, Buf *out) {
    Head h = {0};
    if (im && im->w > 0 && im->h > 0) h = (Head){im->w, im->h, MAX(im->frames, 1), im->opaque, im->delay_ms != NULL && im->frames > 1, was_w, was_h, rounds};
    buf_add(out, &h, sizeof h);
    if (h.delays) buf_add(out, im->delay_ms, (size_t)h.frames * sizeof(i32));
    if (h.w) buf_add(out, im->px, (size_t)h.w * (size_t)h.h * (size_t)h.frames * 4);
}
void box_do_image(const u8 *p, size_t n, Buf *out) {
    Ask a;
    if (n < sizeof a) return;
    memcpy(&a, p, sizeof a);
    p += sizeof a, n -= sizeof a;
    Image *im = image_decode(p, n);
    int w = im ? im->w : 0, h = im ? im->h : 0;
    if (w > 0 && h > 0) {
        if (a.first) im->frames = 1;
        int to_w = w, to_h = h;
        image_size_fit(&to_w, &to_h, a.most_w, a.most_h, a.most_area); // doc_serve.c counts on the same
        Image *small = to_w < w || to_h < h ? image_scale(im, to_w, to_h) : NULL;
        if (small) { image_free(im); im = small; }
    }
    image_to_box(im, w, h, image_rounds_of(p, n), out);
    image_free(im);
}

// ── In the program ──────────────────────────────────────────────
static bool all_opaque(const u32 *px, size_t n) {
    u32 all = ~0u;
    for (size_t i = 0; i < n; i++) all &= px[i];
    return all >> 24 == 255;
}
Image *image_from_box(const void *bytes, size_t n, ImageGot *got) { // NULL also where anything does not fit together: every number here may be a lie
    Head h;
    if (n < sizeof h) return NULL;
    memcpy(&h, bytes, sizeof h);
    if (h.w < 1 || h.h < 1 || h.frames < 1 || (i64)h.w * h.h > MAX_PIXELS || (i64)h.w * h.h * h.frames > MAX_PIXELS) return NULL;
    if (h.was_w < h.w || h.was_h < h.h || (i64)h.was_w * h.was_h > MAX_PIXELS || (h.delays != 0 && h.delays != 1) || (h.frames > 1 && !h.delays)) return NULL;
    size_t times = h.delays ? (size_t)h.frames * sizeof(i32) : 0, pixels = (size_t)h.w * (size_t)h.h * (size_t)h.frames;
    if (n != sizeof h + times + pixels * 4) return NULL;
    Image *im = image_new(h.w, h.h);
    if (!im) return NULL;
    const char *p = (const char *)bytes + sizeof h;
    if (h.frames > 1) {
        im->px = xrealloc(im->px, pixels * 4);
        im->delay_ms = xmalloc(times);
        memcpy(im->delay_ms, p, times);
        for (int i = 0; i < h.frames; i++) im->delay_ms[i] = CLAMP(im->delay_ms[i], 0, SLOWEST);
    }
    im->frames = h.frames;
    memcpy(im->px, p + times, pixels * 4);
    im->opaque = h.opaque && all_opaque(im->px, pixels);
    if (got) got->w = h.was_w, got->h = h.was_h, got->rounds = h.rounds > 0 ? MIN(h.rounds, 1 << 20) : -1;
    return im;
}
// Only those that could have words in them need the box with all the fonts, which takes longer to begin
static bool may_have_words(const u8 *p, size_t n) {
    if (n > 2 && p[0] == 0x1F && p[1] == 0x8B) return true;
    size_t i = 0;
    while (i < n && i < 64 && p[i] != '<') i++;
    return i < n && i < 64 && memmem(p, n, "text", 4);
}
Image *image_foreign(const void *p, size_t n, const ImageAsk *ask, ImageGot *got) {
    ImageGot unused;
    if (!got) got = &unused;
    *got = (ImageGot){.rounds = -1};
    const bool *stop = ask ? ask->stop : NULL;
    if (!p || n < 12 || n > 250u << 20 || (stop && __atomic_load_n(stop, __ATOMIC_RELAXED))) return NULL;
    Ask a = ask ? (Ask){ask->most_area, ask->most_w, ask->most_h, ask->first} : (Ask){0};
    Buf in = {0}, out = {0};
    buf_add(&in, &a, sizeof a);
    buf_add(&in, p, n);
    bool ok = box_job(may_have_words(p, n) ? JOB_SVG : JOB_IMAGE, in.p, in.n, stop, SECONDS, &out, &got->cpu);
    buf_free(&in);
    Image *im = ok ? image_from_box(out.p, out.n, got) : NULL;
    got->lost = !ok && !(stop && __atomic_load_n(stop, __ATOMIC_RELAXED));
    buf_free(&out);
    return im;
}
