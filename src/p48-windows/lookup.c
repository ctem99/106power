// Put into a program on this Mac (DYLD_INSERT_LIBRARIES): its look-ups of the window server and of the render server
// find the project's server. The program, SkyLight and QuartzCore stay as they are.
#include "names.h"
#include <mach/mach.h>
#include <servers/bootstrap.h>
#include <stdint.h>
#include <string.h>

// SkyLight and QuartzCore take the window server's port from the system's own services alone; launchd holds to it by this
// flag, and a program that a user has started is no such service.
enum { BOOTSTRAP_PRIVILEGED_SERVER = 1 << 3 };

extern kern_return_t bootstrap_look_up2(mach_port_t from, const char *name, mach_port_t *port, pid_t process, uint64_t flags);

static const char *ours(const char *name)
{
	if (!strcmp(name, "com.apple.windowserver.active") || !strcmp(name, "com.apple.windowserver"))
		return SERVICE_WINDOWS;
	return strcmp(name, "com.apple.CARenderServer") ? name : SERVICE_LAYERS;
}

static kern_return_t look_up(mach_port_t from, const char *name, mach_port_t *port)
{
	return bootstrap_look_up(from, (char *)ours(name), port);
}

static kern_return_t look_up2(mach_port_t from, const char *name, mach_port_t *port, pid_t process, uint64_t flags)
{
	const char *found = ours(name);
	return bootstrap_look_up2(from, found, port, process, found == name ? flags : flags & ~(uint64_t)BOOTSTRAP_PRIVILEGED_SERVER);
}

__attribute__((used, section("__DATA,__interpose"))) static const struct {
	const void *with, *instead;
} both[] = { { look_up, bootstrap_look_up }, { look_up2, bootstrap_look_up2 } };
