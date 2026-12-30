// The program's own pictures, drawn from the same files that are installed as
// its icon. Small sizes have drawings of their own, set on the pixels.
#include "sys/sys.h"

static const char app16[] = {
#embed "../../packaging/icons/ge.fosta.Mail-16.svg"
    , 0};
static const char app24[] = {
#embed "../../packaging/icons/ge.fosta.Mail-24.svg"
    , 0};
static const char app32[] = {
#embed "../../packaging/icons/ge.fosta.Mail-32.svg"
    , 0};
static const char app48[] = {
#embed "../../packaging/icons/ge.fosta.Mail-48.svg"
    , 0};
static const char app_large[] = {
#embed "../../packaging/icons/ge.fosta.Mail.svg"
    , 0};
static const char tray[] = {
#embed "../../packaging/icons/tray.svg"
    , 0};
static const char tray_unread[] = {
#embed "../../packaging/icons/tray-unread.svg"
    , 0};

static const char *drawing(Brand what, int px) {
    if (what == BRAND_TRAY) return tray;
    if (what == BRAND_TRAY_UNREAD) return tray_unread;
    return px < 20 ? app16 : px < 28 ? app24 : px < 40 ? app32 : px < 60 ? app48 : app_large;
}
const Image *brand_image(Brand what, int px) {
    static struct Made { Brand what; int px; Image *im; } made[8];
    static int next;
    px = CLAMP(px, 8, 1024);
    for (int i = 0; i < COUNT(made); i++) if (made[i].im && made[i].what == what && made[i].px == px) return made[i].im;
    const char *s = drawing(what, px);
    Image *im = svg_decode(s, strlen(s), px, px);
    if (!im) return NULL;
    struct Made *slot = &made[next++ % COUNT(made)];
    image_free(slot->im);
    *slot = (struct Made){what, px, im};
    return im;
}
