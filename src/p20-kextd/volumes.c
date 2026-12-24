/* What of kextd this port leaves out: keeping the boot caches of the disks and of RAID sets up to date. The kernel and its
 * drivers come from the boot loader here, so there is no volume whose caches kextd would have to watch. */
#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <mach/mach.h>
#include <uuid/uuid.h>
#include <IOKit/kext/OSKext.h>
#include "kextd_globals.h"
#include "kextd_watchvol.h"
#include "bootcaches.h"
#include "kextmanager.h"

/* No volume is watched: a program that wants to lock one hears that kextd keeps none of its caches, as Apple's kextd says for a
 * volume without any, and a restart has nothing to wait for. */
int kextd_watch_volumes(int sourcePriority) { return 0; }
void kextd_stop_volwatch(void) { }
Boolean bootedFromDifferentMkext(void) { return false; }

kern_return_t _kextmanager_lock_volume(mach_port_t server, mach_port_t reply, mach_port_t client, uuid_t volume, int wait, int *status)
{
    mach_port_deallocate(mach_task_self(), client);
    *status = gClientUID != 0 ? EPERM : ENOENT;
    return KERN_SUCCESS;
}

kern_return_t _kextmanager_unlock_volume(mach_port_t server, mach_port_t client, uuid_t volume, int status)
{
    mach_port_deallocate(mach_task_self(), client);
    return KERN_SUCCESS;
}

kern_return_t _kextmanager_lock_reboot(mach_port_t server, mach_port_t reply, mach_port_t client, int wait, mountpoint_t volume, int *status)
{
    mach_port_deallocate(mach_task_self(), client);
    volume[0] = '\0';
    *status = gClientUID != 0 ? EPERM : 0;
    return KERN_SUCCESS;
}
