#include "region.h"
#include <errno.h>
#include <string.h>

size_t region_write(int32_t out[REGION_WORDS], struct rect r)
{
	size_t n = 0;
	out[n++] = INT32_MIN;
	out[n++] = 2;
	if (r.w > 0 && r.h > 0) {
		out[n++] = r.y;
		out[n++] = 4;
		out[n++] = r.x;
		out[n++] = r.x + r.w;
		out[n++] = r.y + r.h;
		out[n++] = 2;
	}
	out[n++] = INT32_MAX;
	return n * sizeof *out;
}

int region_bounds(const void *bytes, size_t size, struct rect *r)
{
	size_t words = size / 4, at = 0;
	int32_t last = INT32_MIN;
	int64_t x0 = INT32_MAX, x1 = INT32_MIN, y0 = INT32_MAX, y1 = INT32_MIN;
	bool open = false; // the line before had a span, so it reaches down to this one
	*r = (struct rect){ 0 };
	if (size % 4 || words < 3)
		return EINVAL;
	for (;;) {
		int32_t y, n, x[2];
		if (at >= words)
			return EINVAL;
		memcpy(&y, (const char *)bytes + 4 * at, 4);
		if ((at == 0) != (y == INT32_MIN) || y < last)
			return EINVAL;
		if (open)
			y1 = y;
		if (y == INT32_MAX)
			break;
		if (at + 2 > words)
			return EINVAL;
		memcpy(&n, (const char *)bytes + 4 * at + 4, 4);
		if (n < 2 || n % 2 || (size_t)n > words - at)
			return EINVAL;
		open = n > 2;
		for (int32_t i = 2; i < n; i += 2) {
			memcpy(x, (const char *)bytes + 4 * (at + i), 8);
			if (x[0] >= x[1])
				return EINVAL;
			if (x[0] < x0)
				x0 = x[0];
			if (x[1] > x1)
				x1 = x[1];
		}
		if (open && y < y0)
			y0 = y;
		last = y;
		at += (size_t)n;
	}
	if (x0 < x1) {
		if (x1 - x0 > INT32_MAX || y1 - y0 > INT32_MAX)
			return EINVAL;
		*r = (struct rect){ (int32_t)x0, (int32_t)y0, (int32_t)(x1 - x0), (int32_t)(y1 - y0) };
	}
	return 0;
}
