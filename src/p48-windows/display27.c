// The packed block of message 34003 (GetDisplaySystemState): what SkyLight 27.2.1 reads, in the order in which
// get_current_display_system_state() reads it. All numbers little-endian, nothing aligned:
//   system   u32 version 0, u64 seed, u32 changes, u32 users, u32 ready, u32 failure (2: no display), u32, u8 with a
//            UUID behind it when 1, u32 number of displays, the displays
//   display  u32 version 10, 14 x u32, UUID, 3 x rectangle (4 x f64), size (2 x f64), 20 x u8, 2 x u32,
//            u32 number of modes, the modes, u32 the mode in use, then by version: 1 link (16 bytes), 2 rectangle,
//            3 u32 height of the menu bar, 4 u8, 5 u8 and u64, 6 u8, 7 2 x f64, 8 rectangle, 9 2 x u8, 10 u8
//   mode     u32 version 6, 13 x u32 (f32 at 5 and 13), text of the points' bits with its 0, 4 x u32, u8, then by
//            version: 1 u32 number of links and the links, 2 u8, 3 f32 refresh, 4 u8, 5 u8 and u32, 6 u8
// The meaning of a field is given where a function of SkyLight names it or the display's own numbers show it; the
// others are written as Apple's server writes them for a display without hardware.
#include "display27.h"
#include <math.h>
#include <string.h>

struct writer {
	uint8_t *out;
	size_t size, used;
};

static void put(struct writer *w, const void *bytes, size_t n)
{
	if (w->used + n <= w->size)
		memcpy(w->out + w->used, bytes, n);
	w->used += n;
}

static void little(struct writer *w, uint64_t v, int n)
{
	uint8_t b[8];
	for (int i = 0; i < n; i++)
		b[i] = (uint8_t)(v >> 8 * i);
	put(w, b, (size_t)n);
}

static void u8(struct writer *w, uint8_t v) { little(w, v, 1); }
static void u32(struct writer *w, uint32_t v) { little(w, v, 4); }
static void u64(struct writer *w, uint64_t v) { little(w, v, 8); }

static void f32(struct writer *w, float v)
{
	uint32_t b;
	memcpy(&b, &v, 4);
	u32(w, b);
}

static void f64(struct writer *w, double v)
{
	uint64_t b;
	memcpy(&b, &v, 8);
	u64(w, b);
}

static void rectangle(struct writer *w, double x, double y, double width, double height)
{
	f64(w, x);
	f64(w, y);
	f64(w, width);
	f64(w, height);
}

static void link(struct writer *w)
{
	u32(w, 8); // bits of a colour
	u32(w, 1);
	u64(w, 0);
}

static void mode(struct writer *w, const struct display *d)
{
	static const char bits[] = "--------RRRRRRRRGGGGGGGGBBBBBBBB";
	float per_inch_x = d->width * 25.4f / d->millimetres[0], per_inch_y = d->height * 25.4f / d->millimetres[1];
	u32(w, 6);
	u32(w, 0); // its place in the list
	u32(w, 0); // its number
	u32(w, 1);
	u32(w, 3);
	f32(w, d->refresh);
	u32(w, d->width); // in pixels
	u32(w, d->height);
	u32(w, d->width); // in points
	u32(w, d->height);
	u32(w, d->width * 4); // bytes of a row
	u32(w, (uint32_t)lroundf(per_inch_x));
	u32(w, (uint32_t)lroundf(per_inch_y));
	f32(w, 1); // pixels of a point
	put(w, bits, sizeof bits);
	u32(w, 4);
	u32(w, 32); // bits of a point
	u32(w, 8);  // bits of a colour
	u32(w, 3);  // colours of a point
	u8(w, 0);
	u32(w, 1);
	link(w);
	u8(w, 0);
	f32(w, d->refresh);
	u8(w, 0);
	u8(w, 0);
	u32(w, 0);
	u8(w, 0);
}

static void display(struct writer *w, const struct display *d)
{
	// SkyLight: byte 14 says "connected", 6 and 9 "active", 12 "in a mirror set"; 0, 6, 8 and 16 stand for every display
	static const uint8_t states[20] = { 1, 0, 1, 1, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0 };
	u32(w, 10);
	u32(w, 1); // the display's number
	u32(w, 0);
	u32(w, 0);
	u32(w, 0); // its place in the list
	u32(w, 1); // its bit in a mask of displays
	u32(w, 0);
	u32(w, 0);
	u32(w, 20);
	for (int i = 0; i < 6; i++) // among them maker, model and serial number: none
		u32(w, 0);
	u64(w, 0); // UUID: none
	u64(w, 0);
	rectangle(w, 0, 0, d->width, d->height);
	rectangle(w, 0, 0, d->width, d->height);
	rectangle(w, 0, 0, d->width, d->height); // in pixels
	f64(w, d->millimetres[0] / 25.4); // inches
	f64(w, d->millimetres[1] / 25.4);
	put(w, states, sizeof states);
	u32(w, 0);
	u32(w, 0);
	u32(w, 1);
	mode(w, d);
	u32(w, 0); // the mode in use
	link(w);
	rectangle(w, INFINITY, INFINITY, 0, 0); // the part a camera takes: none
	u32(w, 24); // height of the menu bar
	u8(w, 0);
	u8(w, 0);
	u64(w, 0);
	u8(w, 0);
	f64(w, 0);
	f64(w, 0);
	rectangle(w, INFINITY, INFINITY, 0, 0);
	u8(w, 0);
	u8(w, 0);
	u8(w, 0);
}

size_t display27_state(const struct display *d, void *out, size_t size)
{
	struct writer w = { out, size, 0 };
	u32(&w, 0);
	u64(&w, d->seed);
	u32(&w, d->seed);
	u32(&w, 0);
	u32(&w, 1);
	u32(&w, 0);
	u32(&w, 0);
	u8(&w, 0);
	u32(&w, 1);
	display(&w, d);
	return w.used;
}
