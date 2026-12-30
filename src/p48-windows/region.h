// The form in which programs of 10.13 to 27 send a region: 32-bit words in lines from top to bottom, each
// { y, number of words of this line, x from, x to, ... } and valid down to the next line's y. The first line stands at
// the least number, the region ends at a y of the greatest (read from messages 30263, 30025, 30030 and 30081 of 27.2.1).
#ifndef P48_REGION_H
#define P48_REGION_H
#include "core.h"
#include <stddef.h>
enum { REGION_WORDS = 9 };
size_t region_write(int32_t out[REGION_WORDS], struct rect r);     // the bytes of a region of one rectangle, or of none
int region_bounds(const void *bytes, size_t size, struct rect *r); // 0, or EINVAL for bytes that are no region
#endif
