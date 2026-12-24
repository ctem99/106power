/*
 * The start and the end of cd9660 as a kext: it registers the file system with the kernel through vfs_fsadd,
 * where the kernel's own table held it when it was a part of the kernel (vfsconf in xnu-1228's bsd/vfs/vfs_conf.c,
 * whose name and type number stand here). Nothing asks for a file system by name before a mount does, so the kext
 * has a personality on IOResources, which makes the kernel load it as soon as its BSD part is there.
 *
 * The flags: this file system keeps its own locks (thread safe), takes requests of 64-bit programs, is on a local
 * device, and reads its mount arguments itself (no "generic arguments"), of which the kernel takes the device's
 * path before them.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/mount.h>
#include <sys/vnode.h>
#include <mach/kern_return.h>
#include <mach/kmod.h>

#include <isofs/cd9660/iso.h>

extern struct vfsops cd9660_vfsops;
extern struct vnodeopv_desc cd9660_vnodeop_opv_desc;
extern struct vnodeopv_desc cd9660_cdxaop_opv_desc;
extern struct vnodeopv_desc cd9660_specop_opv_desc;
extern struct vnodeopv_desc cd9660_fifoop_opv_desc;
void cd9660_hashfree(void);

static struct vnodeopv_desc *descriptions[] = {
	&cd9660_vnodeop_opv_desc,
	&cd9660_cdxaop_opv_desc,
	&cd9660_specop_opv_desc,
	&cd9660_fifoop_opv_desc,
	NULL
};

static vfstable_t registered;

kern_return_t
cd9660_module_start(__unused kmod_info_t *info, __unused void *data)
{
	struct vfs_fsentry entry;
	int error;

	if ((error = cd9660_hashinit()) == 0) {
		bzero(&entry, sizeof(entry));
		entry.vfe_vfsops = &cd9660_vfsops;
		entry.vfe_vopcnt = sizeof(descriptions) / sizeof(descriptions[0]) - 1;
		entry.vfe_opvdescs = descriptions;
		entry.vfe_fstypenum = 14;
		strlcpy(entry.vfe_fsname, "cd9660", sizeof(entry.vfe_fsname));
		entry.vfe_flags = VFS_TBLTHREADSAFE | VFS_TBLFSNODELOCK | VFS_TBL64BITREADY | VFS_TBLLOCALVOL;
		if ((error = vfs_fsadd(&entry, &registered)) == 0)
			return KERN_SUCCESS;
		cd9660_hashfree();
	}
	printf("cd9660: cannot register the file system (%d)\n", error);
	return KERN_FAILURE;
}

kern_return_t
cd9660_module_stop(__unused kmod_info_t *info, __unused void *data)
{
	/* fails while a disc is mounted */
	if (vfs_fsremove(registered))
		return KERN_FAILURE;
	cd9660_hashfree();
	return KERN_SUCCESS;
}
