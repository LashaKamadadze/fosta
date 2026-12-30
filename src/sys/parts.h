// What the files of src/sys share with each other.
#pragma once
#include "draw/image.h"
#include "sys/dbus.h"
#include <sys/types.h>

// Called by sys_stop, in this order, while the bus still stands
void notify_end(void);
void tray_end(void);
void portal_end(void);
void instance_end(void);
void events_end(void);
void keyring_end(void);
void a11y_end(void);
void portal_begin(Bus *b);

const char *tr(const char *text) __attribute__((weak)); // the app's; tests of these files alone go without
static inline const char *say(const char *text) { return tr ? tr(text) : text; }

bool plat_headless(void) __attribute__((weak)); // likewise

typedef enum { PX_RGBA, PX_ARGB } PixelOrder; // by bytes, straight alpha
void image_bytes(const Image *im, PixelOrder order, u8 *out); // w * h * 4
Image *image_fit(const Image *im, int size); // centred in a square, NULL if it cannot be

void dumps_as_before(pid_t child); // for a program we started

char *path_to_uri(const char *path);
void file_name_clean(const char *name, Buf *out); // one harmless component

