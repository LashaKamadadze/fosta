// Draws the icon with the program's own code: icons DIR writes DIR/<size>/ge.fosta.Mail.png
#include "sys/sys.h"

int main(int argc, char **argv) {
    static const int sizes[] = {16, 24, 32, 48, 64, 128, 256, 512};
    if (argc != 2) return fputs("icons DIRECTORY\n", stderr), 2;
    for (int i = 0; i < COUNT(sizes); i++) {
        char path[4096];
        const Image *im = brand_image(BRAND_APP, sizes[i]);
        snprintf(path, sizeof path, "%s/%d", argv[1], sizes[i]);
        if (!im || !make_dirs(path)) die("cannot draw %d", sizes[i]);
        snprintf(path, sizeof path, "%s/%d/" APP_ID ".png", argv[1], sizes[i]);
        if (!png_write(path, im->px, im->w, im->h, im->w)) die("cannot write %s", path);
    }
    return 0;
}
