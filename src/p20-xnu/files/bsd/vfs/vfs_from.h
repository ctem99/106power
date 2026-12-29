/*
 * Calls on files that take a starting directory (106power). bsd/vfs/vfs_syscalls.c does the work of a call and of its
 * older form without a directory in one function, named <call>_from; bsd/vfs/vfs_from.c has the system calls.
 *
 * `fd' is the directory a relative path starts from, or AT_FDCWD; `flag' the AT_ flags of the call. What is not listed
 * at a function as its own flag is for namei_from() (bsd/vfs/vfs_lookup.c) or is ignored: the system call refuses
 * what it does not know. All return 0 or an error number.
 */
#ifndef _VFS_VFS_FROM_H_
#define _VFS_VFS_FROM_H_

#ifdef BSD_KERNEL_PRIVATE

#include <sys/types.h>
#include <sys/namei.h>
#include <sys/file_internal.h>
#include <sys/attr.h>
#include <sys/sysproto.h>

/* flags of renameatx_np, with the values of xnu-12377.121.6 bsd/sys/stdio.h */
#define RENAME_SECLUDE		0x00000001
#define RENAME_SWAP		0x00000002	/* the two names are exchanged */
#define RENAME_EXCL		0x00000004	/* EEXIST where the new name exists */
#define RENAME_NOFOLLOW_ANY	0x00000010
#define RENAME_RESOLVE_BENEATH	0x00000020

int	open1(vfs_context_t ctx, struct nameidata *ndp, int uflags, struct vnode_attr *vap, int32_t *retval);
int	open1_withinit(vfs_context_t ctx, struct nameidata *ndp, int uflags, struct vnode_attr *vap,
	    fp_initfn_t fp_init, void *initarg, int32_t *retval);
int	mknod_from(proc_t p, int fd, user_addr_t path, int mode, int dev);
int	mkfifo_from(proc_t p, int fd, user_addr_t path, int mode);
int	link_from(vfs_context_t ctx, int fd1, user_addr_t path, int fd2, user_addr_t newname, int flag);	/* AT_SYMLINK_FOLLOW */
int	symlink_from(proc_t p, user_addr_t target, int fd, user_addr_t newname);
int	unlink1(vfs_context_t ctx, struct nameidata *ndp, int nodelbusy);
int	access_from(int fd, user_addr_t path, int amode, int flag);	/* AT_EACCESS, AT_SYMLINK_NOFOLLOW */
int	stat2(vfs_context_t ctx, struct nameidata *ndp, user_addr_t ub, user_addr_t xsecurity,
	    user_addr_t xsecurity_size, int isstat64);
int	fstat1(proc_t p, int fd, user_addr_t ub, user_addr_t xsecurity, user_addr_t xsecurity_size, int isstat64);
int	readlink_from(proc_t p, int fd, user_addr_t path, user_addr_t buf, int count, int32_t *retval);
int	chflags_from(int fd, user_addr_t path, int flags, int flag);	/* AT_SYMLINK_NOFOLLOW */
int	chmod1(vfs_context_t ctx, int fd, user_addr_t path, struct vnode_attr *vap, int flag);	/* the same */
int	chown1(vfs_context_t ctx, int fd, user_addr_t path, int uid, int gid, int flag);	/* the same */
int	rename_from(vfs_context_t ctx, int fromfd, user_addr_t from, int tofd, user_addr_t to, u_int flags); /* RENAME_ */
int	mkdir_from(proc_t p, int fd, user_addr_t path, int mode);
int	rmdir_from(vfs_context_t ctx, int fd, user_addr_t dirpath, int flag);

errno_t	vnode_readdir64(vnode_t vp, struct uio *uio, int flags, int *eofflag, int *numdirent, vfs_context_t ctxp);

/* bsd/vfs/vfs_attrlist.c, for bsd/vfs/vfs_attrfrom.c */
int	getattrlist_vp(vnode_t vp, struct getattrlist_args *uap, struct attrlist *kalp, const char *name, proc_t p,
	    vfs_context_t ctx);
int	getattrlist_internal(vnode_t vp, struct getattrlist_args *uap, proc_t p, vfs_context_t ctx);
int	setattrlist_internal(vnode_t vp, struct setattrlist_args *uap, proc_t p, vfs_context_t ctx);
void	getattrlist_error(vnode_t vp, struct attrlist *alp, u_long options, caddr_t buf, size_t bufsize, int error,
	    const char *name, proc_t p);

#endif /* BSD_KERNEL_PRIVATE */

#endif /* !_VFS_VFS_FROM_H_ */
