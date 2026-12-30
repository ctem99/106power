#include "core.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

struct display the_display = { .width = 1920, .height = 1080, .refresh = 60, .seed = 1, .millimetres = { 508, 286 } };
struct core_hooks hooks;

static struct connection connections[CONNECTIONS];
static struct window windows[WINDOWS];
static uint32_t order[WINDOWS]; // ids, the frontmost first
static uint32_t ordered, last_connection, last_window;

struct connection *connection_new(uint32_t port, uint32_t layers, const char *name)
{
	for (int i = 0; i < CONNECTIONS; i++) {
		struct connection *c = &connections[i];
		if (c->id)
			continue;
		*c = (struct connection){ .id = ++last_connection, .port = port, .layers = layers };
		snprintf(c->name, sizeof c->name, "%s", name ? name : "");
		return c;
	}
	return 0;
}

struct connection *connection_of_port(uint32_t port)
{
	for (int i = 0; i < CONNECTIONS; i++)
		if (connections[i].id && connections[i].port == port)
			return &connections[i];
	return 0;
}

void connection_end(struct connection *c)
{
	for (int i = 0; i < WINDOWS; i++)
		if (windows[i].id && windows[i].owner == c->id)
			window_end(&windows[i]);
	if (hooks.connection_gone)
		hooks.connection_gone(c);
	c->id = 0;
}

struct window *window_new(uint32_t owner, struct rect frame, uint32_t layers, uint64_t tags)
{
	for (int i = 0; i < WINDOWS; i++) {
		struct window *w = &windows[i];
		if (w->id)
			continue;
		*w = (struct window){ .id = ++last_window, .owner = owner, .layers = layers, .tags = tags, .frame = frame, .dirty = true };
		return w;
	}
	return 0;
}

struct window *window_by_id(uint32_t id)
{
	for (int i = 0; id && i < WINDOWS; i++)
		if (windows[i].id == id)
			return &windows[i];
	return 0;
}

struct window *window_of_layers(uint32_t layers)
{
	for (int i = 0; layers && i < WINDOWS; i++)
		if (windows[i].id && windows[i].layers == layers)
			return &windows[i];
	return 0;
}

struct window *window_next(struct window *w)
{
	for (int i = w ? (int)(w - windows) + 1 : 0; i < WINDOWS; i++)
		if (windows[i].id)
			return &windows[i];
	return 0;
}

static void order_out(struct window *w)
{
	uint32_t place = window_place(w);
	if (place == ordered)
		return;
	memmove(order + place, order + place + 1, (ordered - place - 1) * sizeof *order);
	ordered--;
	w->ordered = false;
}

void window_end(struct window *w)
{
	order_out(w);
	if (hooks.window_gone)
		hooks.window_gone(w);
	w->id = 0;
}

// the place in the order, or the number of ordered windows for one that is out
uint32_t window_place(const struct window *w)
{
	uint32_t i = 0;
	while (i < ordered && order[i] != w->id)
		i++;
	return i;
}

int window_order(struct window *w, int place, uint32_t relative)
{
	struct window *other = window_by_id(relative);
	if (relative && (!other || !other->ordered || other == w))
		return EINVAL;
	order_out(w);
	if (!place)
		return 0;
	uint32_t at = place > 0 ? 0 : ordered; // without a neighbour: in front of all, behind all
	if (other)
		at = window_place(other) + (place < 0);
	memmove(order + at + 1, order + at, (ordered - at) * sizeof *order);
	order[at] = w->id;
	ordered++;
	w->ordered = true;
	return 0;
}
