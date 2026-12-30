// The window server's core: connections, windows, the display. No byte order, no message and no library of a release
// is known here; the front ends translate their languages into these calls, the layer part draws what a window holds.
#ifndef P48_CORE_H
#define P48_CORE_H
#include <stdbool.h>
#include <stdint.h>

enum { WINDOWS = 1024, CONNECTIONS = 256 };

struct rect { int32_t x, y, w, h; };

struct connection {
	uint32_t id;            // 0: free
	uint32_t port;          // the front end's name of the port its messages come in on
	uint32_t shared;        // the front end's name of its shared page
	uint32_t layers;        // the program's own tree of layers, 0: none
	char name[64];
};

struct window {
	uint32_t id;            // 0: free
	uint32_t owner;         // a connection's id
	uint32_t layers;        // the tree of layers that is its picture, 0: none
	uint64_t tags;
	struct rect frame;      // on the desktop, the origin at the upper left
	struct rect opaque;     // inside the window
	bool ordered;
	bool dirty;             // its picture is older than its content
	bool watched;           // the layer part tells of changes of its tree
	void *shared;           // the front end's page about it
	uint32_t shared_port;
};

struct display {
	uint32_t width, height; // points and pixels, one for one
	float refresh;
	uint32_t seed;          // counts the changes of the arrangement
	uint32_t millimetres[2];
};

extern struct display the_display;

struct connection *connection_new(uint32_t port, uint32_t layers, const char *name);
struct connection *connection_of_port(uint32_t port);
void connection_end(struct connection *c);      // its windows end with it

struct window *window_new(uint32_t owner, struct rect frame, uint32_t layers, uint64_t tags);
struct window *window_by_id(uint32_t id);
struct window *window_of_layers(uint32_t layers);
struct window *window_next(struct window *w);   // the window after w in the table, the first for a null pointer
void window_end(struct window *w);
int window_order(struct window *w, int place, uint32_t relative); // place 1 above, -1 below, 0 out; 0 or an error
uint32_t window_place(const struct window *w);  // 0 for the frontmost

// what a front end or the drawing part does when the core changes something of theirs
struct core_hooks {
	void (*window_gone)(struct window *w);
	void (*connection_gone)(struct connection *c);
};
extern struct core_hooks hooks;
#endif
