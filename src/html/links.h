// Addresses and declarations judged as strings (links.c, sanitize.c). Both sides of the box ask these: nothing here reads HTML.
#pragma once
#include "base/base.h"

bool link_ok(const char *href);      // a scheme a letter may point to
bool link_deceptive(const char *text, const char *href);
bool image_quotable(const char *url); // the address of a picture may stand in HTML for an answer or another program. Whoever writes such HTML and whoever checks it ask this one
bool url_host(const char *url, char *out, size_t size);
bool css_harmless(const char *s, size_t n); // of a style attribute: nothing in it fetches anything or runs
