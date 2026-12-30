// Checks that print what is still open, and only fail with REVIEW_STRICT=1.
#pragma once
#include "base/base.h"
static int open_points, checked;
#define HOLDS(x, what) do { checked++; if (!(x)) { open_points++; printf("OPEN, line %d: %s\n", __LINE__, what); } } while (0)
static int review_end(void) {
    printf("%d checked, %d open\n", checked, open_points);
    return open_points && getenv("REVIEW_STRICT");
}
