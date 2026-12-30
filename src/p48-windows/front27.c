#include "front27.h"
#include "display27.h"
#include "region.h"
#include "rendezvous27.h"
#include "services27.h"
#include "server27.h"
#include "displays27.h"
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_vm.h>
#include <mach/notify.h>
#include <stdio.h>
#include <string.h>

enum {
	VERSION_MAJOR = 600,           // connect_and_check() of 27.2.1 takes this version and no other
	SRGB_BY_NUMBER = 15,           // sRGB in a property list of CoreGraphics
	EVENT_BOARD_BYTES = 0x410,     // sizes that SkyLight maps
	EVENT_SOURCE_BYTES = 0x3c8,
	DISPLAY_INTERLOCKS_BYTES = 0x28,
	DISPLAY_SUMMARY_BYTES = 0x3600,
	DISPLAY_LIVE_BYTES = 0x3620,
	CONNECTION_PAGE_BYTES = 0x40,
	WINDOW_PAGE_BYTES = 0xb0,
	DEPTH_32 = 4,
	STATE_ON_CREATION = 7,
	WINDOW_SIDE = 16384,           // the longest side of a window, in points
};

// The number of a window's colours is CGColorSpaceGetIdentifier() of them: the program makes the space from the
// description of message 32054 and drops it when its number differs from the one it asked for.
#define COLOURS_SRGB ((int)0xdf7d28d9)

// the page about a window that its program reads; SkyLight 27.2.1 maps 176 bytes of it. The fields without a name hold
// what Apple's server writes for a plain window.
struct page_window {
	uint32_t one, two, also_one;
	float origin[2];
	float to_window[6];        // from the desktop to the window
	float matrix[16];          // the same in three dimensions
	int32_t place;             // -1 while it is out
	uint32_t unknown70[2];
	uint32_t ordered;
	uint32_t unknown7c[3];
	uint32_t visible;
	uint32_t unknown8c;
	uint32_t drawn;
	uint32_t unknown94;
	uint32_t owner[3];
	uint32_t unknowna4[3];
};
_Static_assert(sizeof(struct page_window) == WINDOW_PAGE_BYTES, "the window's page has 176 bytes");

struct shared {
	mach_port_t port;
	uint32_t *memory;
};

static mach_port_t all_ports, server_port, session_port;
static struct shared event_board, event_source, display_interlocks, display_summary, display_live;

static kern_return_t shared_new(struct shared *s, size_t size, vm_prot_t rights)
{
	mach_vm_address_t at = 0;
	memory_object_size_t whole = round_page(size);
	kern_return_t e = mach_vm_allocate(mach_task_self(), &at, whole, VM_FLAGS_ANYWHERE);
	if (e)
		return e;
	e = mach_make_memory_entry_64(mach_task_self(), &whole, at, rights, &s->port, MACH_PORT_NULL);
	if (e)
		mach_vm_deallocate(mach_task_self(), at, whole);
	else
		s->memory = (uint32_t *)at;
	return e;
}

// a reply moves a send right away: one more of a right that stays here
static kern_return_t one_more(mach_port_t port, mach_port_t *out)
{
	*out = port;
	return mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_SEND, 1);
}

static kern_return_t receive_port(mach_port_t *port)
{
	kern_return_t e = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, port);
	return e ? e : mach_port_move_member(mach_task_self(), *port, all_ports);
}

static kern_return_t bytes_out(const void *from, size_t size, bytes_t *out, mach_msg_type_number_t *count)
{
	vm_address_t at = 0;
	kern_return_t e = size ? vm_allocate(mach_task_self(), &at, size, VM_FLAGS_ANYWHERE) : 0;
	if (e)
		return e;
	if (size)
		memcpy((void *)at, from, size);
	*out = (bytes_t)at;
	*count = (mach_msg_type_number_t)size;
	return 0;
}

static kern_return_t plist_out(CFTypeRef value, bytes_t *out, mach_msg_type_number_t *count)
{
	CFDataRef bytes = CFPropertyListCreateData(0, value, kCFPropertyListBinaryFormat_v1_0, 0, 0);
	if (!bytes)
		return KERN_RESOURCE_SHORTAGE;
	kern_return_t e = bytes_out(CFDataGetBytePtr(bytes), (size_t)CFDataGetLength(bytes), out, count);
	CFRelease(bytes);
	return e;
}

// Memory that came with a request belongs to the routine once it answers without an error; after an error the server
// gives it back together with the request.
static void take(bytes_t bytes, mach_msg_type_number_t count)
{
	vm_deallocate(mach_task_self(), (vm_address_t)bytes, count);
}

static struct window *window_of(mach_port_t connection, int number)
{
	struct connection *c = connection_of_port(connection);
	struct window *w = window_by_id((uint32_t)number);
	return c && w && w->owner == c->id ? w : 0;
}

void front27_window_changed(struct window *w)
{
	struct page_window *p = w->shared;
	if (!p)
		return;
	float x = w->frame.x, y = w->frame.y;
	*p = (struct page_window){
		.one = 1, .two = 2, .also_one = 1,
		.origin = { x, y },
		.to_window = { 1, 0, 0, 1, -x, -y },
		.matrix = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -x, -y, 0, 1 },
		.place = w->ordered ? (int32_t)window_place(w) : -1,
		.ordered = w->ordered, .visible = w->ordered, .drawn = w->ordered,
		.owner = { w->owner, w->owner, w->owner },
	};
}

static void window_gone(struct window *w)
{
	if (!w->shared)
		return;
	mach_port_deallocate(mach_task_self(), w->shared_port);
	vm_deallocate(mach_task_self(), (vm_address_t)w->shared, round_page(WINDOW_PAGE_BYTES));
}

static void connection_gone(struct connection *c)
{
	mach_port_deallocate(mach_task_self(), c->shared);
	mach_port_mod_refs(mach_task_self(), c->port, MACH_PORT_RIGHT_RECEIVE, -1);
}

kern_return_t front27_start(mach_port_t ports, mach_port_t *server)
{
	kern_return_t e;
	all_ports = ports;
	hooks = (struct core_hooks){ window_gone, connection_gone };
	if ((e = receive_port(&server_port)) || (e = receive_port(&session_port)) ||
	    (e = shared_new(&event_board, EVENT_BOARD_BYTES, VM_PROT_READ)) ||
	    (e = shared_new(&event_source, EVENT_SOURCE_BYTES, VM_PROT_READ)) ||
	    (e = shared_new(&display_interlocks, DISPLAY_INTERLOCKS_BYTES, VM_PROT_READ | VM_PROT_WRITE)) ||
	    (e = shared_new(&display_summary, DISPLAY_SUMMARY_BYTES, VM_PROT_READ)) ||
	    (e = shared_new(&display_live, DISPLAY_LIVE_BYTES, VM_PROT_READ)))
		return e;
	display_summary.memory[0] = 1; // displays
	display_summary.memory[1] = the_display.seed;
	display_summary.memory[3] = 1;
	*server = server_port;
	return mach_port_insert_right(mach_task_self(), server_port, server_port, MACH_MSG_TYPE_MAKE_SEND);
}

bool front27_answer(mach_msg_header_t *in, mach_msg_header_t *out)
{
	return rendezvous27_server(in, out) || services27_server(in, out) || server27_server(in, out) || displays27_server(in, out);
}

const char *front27_name(mach_msg_id_t number)
{
	static const struct {
		const char *name;
		int number;
	} names[] = {
#ifdef subsystem_to_name_map_rendezvous27
		subsystem_to_name_map_rendezvous27,
#endif
#ifdef subsystem_to_name_map_services27
		subsystem_to_name_map_services27,
#endif
#ifdef subsystem_to_name_map_server27
		subsystem_to_name_map_server27,
#endif
#ifdef subsystem_to_name_map_displays27
		subsystem_to_name_map_displays27,
#endif
	};
	for (size_t i = 0; i < sizeof names / sizeof *names; i++)
		if (names[i].number == number)
			return names[i].name;
	return "not in the language";
}

kern_return_t s27_GetServerVersion(mach_port_t server, mach_port_t *session, int *major, int *minor, int *allowed)
{
	(void)server;
	*major = VERSION_MAJOR;
	*minor = 0;
	*allowed = 1;
	return s27_GetSessionPort(server, session);
}

kern_return_t s27_GetSessionPort(mach_port_t server, mach_port_t *session)
{
	(void)server;
	*session = session_port;
	return mach_port_insert_right(mach_task_self(), session_port, session_port, MACH_MSG_TYPE_MAKE_SEND);
}

kern_return_t s27_NewConnectionPort(mach_port_t server, mach_port_t program, mach_port_t identity, name27_t name, int first, int second,
	int third, int layers, mach_port_t *connection, mach_port_t *page, int *number)
{
	(void)server, (void)first, (void)second, (void)third;
	mach_port_t port, before = MACH_PORT_NULL;
	struct shared about;
	kern_return_t e = receive_port(&port);
	if (e)
		return e;
	struct connection *c = 0;
	if (!(e = shared_new(&about, CONNECTION_PAGE_BYTES, VM_PROT_READ))) {
		about.memory[0] = 1;
		vm_deallocate(mach_task_self(), (vm_address_t)about.memory, round_page(CONNECTION_PAGE_BYTES)); // the entry holds it
		if (!(c = connection_new(port, (uint32_t)layers, name)))
			e = KERN_RESOURCE_SHORTAGE;
	}
	if (!c) {
		mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
		return e;
	}
	c->shared = about.port;
	*number = (int)c->id;
	*connection = port;
	// the end of the program is the end of the last right to send to its connection
	if ((e = mach_port_insert_right(mach_task_self(), port, port, MACH_MSG_TYPE_MAKE_SEND)) ||
	    (e = mach_port_request_notification(mach_task_self(), port, MACH_NOTIFY_NO_SENDERS, 1, port, MACH_MSG_TYPE_MAKE_SEND_ONCE, &before)) ||
	    (e = one_more(about.port, page))) {
		connection_end(c);
		return e;
	}
	mach_port_deallocate(mach_task_self(), program); // the port for events to it: nothing sends any yet
	mach_port_deallocate(mach_task_self(), identity);
	return 0;
}

kern_return_t s27_GetDebugOptions(mach_port_t server, int *options)
{
	(void)server;
	*options = 0;
	return 0;
}

kern_return_t s27_GetEventShmem(mach_port_t server, mach_port_t *board, mach_port_t *source)
{
	(void)server;
	kern_return_t e = one_more(event_board.port, board);
	return e ? e : one_more(event_source.port, source);
}

kern_return_t s27_CopyColorSpace(mach_port_t server, int colours, bytes_t *description, mach_msg_type_number_t *count)
{
	(void)server;
	if (colours != COLOURS_SRGB)
		return KERN_INVALID_ARGUMENT;
	int number = SRGB_BY_NUMBER;
	CFNumberRef value = CFNumberCreate(0, kCFNumberIntType, &number);
	kern_return_t e = plist_out(value, description, count);
	CFRelease(value);
	return e;
}

kern_return_t s27_GetDisplaySystemState(mach_port_t server, uint64_t seed, bytes_t *state, mach_msg_type_number_t *count)
{
	(void)server;
	uint8_t block[4096];
	size_t size = seed == the_display.seed ? 0 : display27_state(&the_display, block, sizeof block);
	return size > sizeof block ? KERN_RESOURCE_SHORTAGE : bytes_out(block, size, state, count);
}

kern_return_t s27_GetDisplayShmem(mach_port_t server, mach_port_t *interlocks, mach_port_t *summary, mach_port_t *live)
{
	(void)server;
	kern_return_t e = one_more(display_interlocks.port, interlocks);
	if (!e)
		e = one_more(display_summary.port, summary);
	return e ? e : one_more(display_live.port, live);
}

kern_return_t s27_CreateWindow(mach_port_t connection, int backing, bytes_t shape, mach_msg_type_number_t count, int options, uint64_t tags,
	int layers, mach_port_t *page, int *window, int *owner, uint64_t *state, int *colours)
{
	(void)backing, (void)options;
	struct rect frame;
	struct shared about;
	struct connection *c = connection_of_port(connection);
	if (!c || region_bounds(shape, count, &frame) || frame.w > WINDOW_SIDE || frame.h > WINDOW_SIDE)
		return KERN_INVALID_ARGUMENT;
	kern_return_t e = shared_new(&about, WINDOW_PAGE_BYTES, VM_PROT_READ);
	if (e)
		return e;
	struct window *w = window_new(c->id, frame, (uint32_t)layers, tags);
	if (!w) {
		mach_port_deallocate(mach_task_self(), about.port);
		vm_deallocate(mach_task_self(), (vm_address_t)about.memory, round_page(WINDOW_PAGE_BYTES));
		return KERN_RESOURCE_SHORTAGE;
	}
	w->shared = about.memory;
	w->shared_port = about.port;
	front27_window_changed(w);
	*window = (int)w->id;
	*owner = (int)c->id;
	*state = STATE_ON_CREATION;
	*colours = COLOURS_SRGB;
	if ((e = one_more(about.port, page)))
		window_end(w);
	else
		take(shape, count);
	return e;
}

kern_return_t s27_TerminateWindow(mach_port_t connection, int window)
{
	struct window *w = window_of(connection, window);
	if (!w)
		return KERN_INVALID_ARGUMENT;
	window_end(w);
	return 0;
}

kern_return_t s27_MoveWindow(mach_port_t connection, int window, int x, int y)
{
	struct window *w = window_of(connection, window);
	if (!w)
		return KERN_INVALID_ARGUMENT;
	w->frame.x = x;
	w->frame.y = y;
	front27_window_changed(w);
	return 0;
}

kern_return_t s27_OrderWindow(mach_port_t connection, int window, int place, int relative)
{
	struct window *w = window_of(connection, window);
	if (!w || window_order(w, place, (uint32_t)relative))
		return KERN_INVALID_ARGUMENT;
	for (w = window_next(0); w; w = window_next(w))
		front27_window_changed(w);
	return 0;
}

kern_return_t s27_GetWindowDepth(mach_port_t connection, int window, int *depth)
{
	*depth = DEPTH_32;
	return window_of(connection, window) ? 0 : KERN_INVALID_ARGUMENT;
}

kern_return_t s27_SetWindowOpaqueShape(mach_port_t connection, int window, bytes_t shape, mach_msg_type_number_t count)
{
	struct rect r;
	struct window *w = window_of(connection, window);
	if (!w || region_bounds(shape, count, &r))
		return KERN_INVALID_ARGUMENT;
	w->opaque = r;
	take(shape, count);
	return 0;
}

kern_return_t s27_GetWindowClipShape(mach_port_t connection, int window, bytes_t *shape, mach_msg_type_number_t *count)
{
	int32_t words[REGION_WORDS];
	struct window *w = window_of(connection, window);
	if (!w)
		return KERN_INVALID_ARGUMENT;
	return bytes_out(words, region_write(words, (struct rect){ 0, 0, w->frame.w, w->frame.h }), shape, count);
}

kern_return_t s27_FlushRegion(mach_port_t connection, int window, bytes_t shape, mach_msg_type_number_t count)
{
	struct rect r;
	struct window *w = window_of(connection, window);
	if (!w || region_bounds(shape, count, &r))
		return KERN_INVALID_ARGUMENT;
	w->dirty = true;
	take(shape, count);
	return 0;
}

kern_return_t s27_GetWindowResolution(mach_port_t connection, int window, float *resolution)
{
	*resolution = 1;
	return window_of(connection, window) ? 0 : KERN_INVALID_ARGUMENT;
}

kern_return_t s27_SetProcessNotifyInterests(mach_port_t connection, int set, kinds_t kinds, mach_msg_type_number_t count)
{
	(void)set, (void)kinds, (void)count; // nothing of what a program can ask to be told happens here yet
	return connection_of_port(connection) ? 0 : KERN_INVALID_ARGUMENT;
}

// keys of the list: the reply of Apple's server; no device is attached here
kern_return_t s27_GetDevices(mach_port_t connection, bytes_t *devices, mach_msg_type_number_t *count)
{
	(void)connection;
	const CFStringRef lists[] = { CFSTR("SLBuiltInDeviceIDs"), CFSTR("SLKeyboardDeviceIDs"), CFSTR("SLTrackpadDeviceIDs"),
		CFSTR("SLGestureScrollDeviceIDs"), CFSTR("SLGestureScrollTrackpadDeviceIDs"), CFSTR("SLMouseDeviceIDs"),
		CFSTR("SLTouchBarDeviceIDs"), CFSTR("SLSidecarDeviceIDs"), CFSTR("SLBuiltInMultitouchDeviceIDs") };
	CFMutableDictionaryRef all = CFDictionaryCreateMutable(0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	CFArrayRef none = CFArrayCreate(0, 0, 0, &kCFTypeArrayCallBacks);
	CFDictionaryRef empty = CFDictionaryCreate(0, 0, 0, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	for (size_t i = 0; i < sizeof lists / sizeof *lists; i++)
		CFDictionarySetValue(all, lists[i], none);
	CFDictionarySetValue(all, CFSTR("SLDeviceDictionaries"), empty);
	kern_return_t e = plist_out(all, devices, count);
	CFRelease(empty);
	CFRelease(none);
	CFRelease(all);
	return e;
}

kern_return_t s27_GetUnifiedKeyMapping(mach_port_t connection, int *mapping)
{
	(void)connection;
	*mapping = 0;
	return 0;
}

kern_return_t s27_SetWindowClientPerceivedType(mach_port_t connection, int window, int kind)
{
	(void)kind;
	return window_of(connection, window) ? 0 : KERN_INVALID_ARGUMENT;
}
