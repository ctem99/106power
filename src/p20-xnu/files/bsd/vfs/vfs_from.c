/*
 * The calls on files by descriptor, under the numbers and with the arguments, answers and errors of xnu-12377.121.6
 * (bsd/kern/syscalls.master 463 to 475, 488, 553 and 554; bsd/vfs/vfs_syscalls.c) and, for fchflagsat, of
 * macOS 27.3.1, whose source is not published (106power). Each is the older call with a starting directory:
 * bsd/vfs/vfs_from.h. getattrlistat, setattrlistat and getattrlistbulk are in bsd/vfs/vfs_attrlist.c.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/namei.h>
#include <sys/filedesc.h>
#include <sys/kernel.h>
#include <sys/file_internal.h>
#include <sys/stat.h>
#include <sys/vnode_internal.h>
#include <sys/proc_internal.h>
#include <sys/kauth.h>
#include <sys/fcntl.h>
#include <sys/sysproto.h>
#include <sys/user.h>
#include <vfs/vfs_from.h>
#include <security/audit/audit.h>

/* what namei_from() takes; every call with flags allows them */
#define AT_WALK	(AT_SYMLINK_NOFOLLOW_ANY | AT_RESOLVE_BENEATH | AT_UNIQUE)

int
openat(proc_t p, struct openat_args *uap, int32_t *retval)
{
	__pthread_testcancel(1);
	return (openat_nocancel(p, (struct openat_nocancel_args *)uap, retval));
}

int
openat_nocancel(proc_t p, struct openat_nocancel_args *uap, int32_t *retval)
{
	vfs_context_t ctx = vfs_context_current();
	struct vnode_attr va;
	struct nameidata nd;
	int cmode;

	AUDIT_ARG(fd, uap->fd);
	VATTR_INIT(&va);
	/* Mask off all but regular access permissions */
	cmode = ((uap->mode &~ p->p_fd->fd_cmask) & ALLPERMS) & ~S_ISTXT;
	VATTR_SET(&va, va_mode, cmode & ACCESSPERMS);

	NDINIT(&nd, LOOKUP, FOLLOW | AUDITVNPATH1, UIO_USERSPACE, uap->path, ctx);
	namei_from(&nd, uap->fd, 0);
	return (open1(ctx, &nd, uap->flags, &va, retval));
}

int
renameat(__unused proc_t p, struct renameat_args *uap, __unused int32_t *retval)
{
	AUDIT_ARG(fd, uap->fromfd);
	return (rename_from(vfs_context_current(), uap->fromfd, uap->from, uap->tofd, uap->to, 0));
}

int
renameatx_np(__unused proc_t p, struct renameatx_np_args *uap, __unused int32_t *retval)
{
	if (uap->flags & ~(RENAME_SECLUDE | RENAME_EXCL | RENAME_SWAP | RENAME_NOFOLLOW_ANY | RENAME_RESOLVE_BENEATH))
		return (EINVAL);
	if ((uap->flags & (RENAME_EXCL | RENAME_SWAP)) == (RENAME_EXCL | RENAME_SWAP))
		return (EINVAL);
	AUDIT_ARG(fd, uap->fromfd);
	return (rename_from(vfs_context_current(), uap->fromfd, uap->from, uap->tofd, uap->to, uap->flags));
}

int
faccessat(__unused proc_t p, struct faccessat_args *uap, __unused int32_t *retval)
{
	if (uap->flag & ~(AT_EACCESS | AT_SYMLINK_NOFOLLOW | AT_WALK))
		return (EINVAL);
	AUDIT_ARG(fd, uap->fd);
	return (access_from(uap->fd, uap->path, uap->amode, uap->flag));
}

int
fchmodat(__unused proc_t p, struct fchmodat_args *uap, __unused int32_t *retval)
{
	struct vnode_attr va;

	if (uap->flag & ~(AT_SYMLINK_NOFOLLOW | AT_WALK))
		return (EINVAL);
	AUDIT_ARG(fd, uap->fd);
	VATTR_INIT(&va);
	VATTR_SET(&va, va_mode, uap->mode & ALLPERMS);
	return (chmod1(vfs_context_current(), uap->fd, uap->path, &va, uap->flag));
}

int
fchownat(__unused proc_t p, struct fchownat_args *uap, __unused int32_t *retval)
{
	if (uap->flag & ~(AT_SYMLINK_NOFOLLOW | AT_WALK))
		return (EINVAL);
	AUDIT_ARG(fd, uap->fd);
	return (chown1(vfs_context_current(), uap->fd, uap->path, uap->uid, uap->gid, uap->flag));
}

int
fchflagsat(__unused proc_t p, struct fchflagsat_args *uap, __unused int32_t *retval)
{
	/* no AT_UNIQUE in 27.2.1 */
	if (uap->flag & ~(AT_SYMLINK_NOFOLLOW | AT_SYMLINK_NOFOLLOW_ANY | AT_RESOLVE_BENEATH))
		return (EINVAL);
	AUDIT_ARG(fd, uap->fd);
	return (chflags_from(uap->fd, uap->path, uap->flags, uap->flag));
}

/*
 * AT_FDONLY asks for the descriptor itself, and the path is not read; the descriptor has to be a file's.
 * AT_REALDEV asks for the device a file of a joined volume group lies on: no volume here is part of one.
 */
static int
fstatat_common(proc_t p, int fd, user_addr_t path, user_addr_t ub, int flag, int isstat64)
{
	vfs_context_t ctx = vfs_context_current();
	struct nameidata nd;

	if (flag & ~(AT_SYMLINK_NOFOLLOW | AT_REALDEV | AT_FDONLY | AT_WALK))
		return (EINVAL);
	AUDIT_ARG(fd, fd);
	if (flag & AT_FDONLY) {
		struct fileproc *fp;
		vnode_t vp;
		int error;

		if ((error = fp_getfvp(p, fd, &fp, &vp)) != 0)
			return (error);
		error = fstat1(p, fd, ub, 0, 0, isstat64);
		(void) fp_drop(p, fd, fp, 0);
		return (error);
	}
	NDINIT(&nd, LOOKUP, NOTRIGGER | AUDITVNPATH1 |
	    ((flag & (AT_SYMLINK_NOFOLLOW | AT_SYMLINK_NOFOLLOW_ANY)) ? NOFOLLOW : FOLLOW), UIO_USERSPACE, path, ctx);
	namei_from(&nd, fd, flag);
	return (stat2(ctx, &nd, ub, 0, 0, isstat64));
}

int
fstatat(proc_t p, struct fstatat_args *uap, __unused int32_t *retval)
{
	return (fstatat_common(p, uap->fd, uap->path, uap->ub, uap->flag, 0));
}

int
fstatat64(proc_t p, struct fstatat64_args *uap, __unused int32_t *retval)
{
	return (fstatat_common(p, uap->fd, uap->path, uap->ub, uap->flag, 1));
}

int
linkat(__unused proc_t p, struct linkat_args *uap, __unused int32_t *retval)
{
	if (uap->flag & ~(AT_SYMLINK_FOLLOW | AT_WALK))
		return (EINVAL);
	AUDIT_ARG(fd, uap->fd1);
	return (link_from(vfs_context_current(), uap->fd1, uap->path, uap->fd2, uap->link, uap->flag));
}

/*
 * AT_REMOVEDIR_DATALESS and AT_SYSTEM_DISCARDED speak of files whose content is elsewhere, which no file system here
 * has: such a folder is removed as any other.
 */
int
unlinkat(__unused proc_t p, struct unlinkat_args *uap, __unused int32_t *retval)
{
	vfs_context_t ctx = vfs_context_current();
	struct nameidata nd;

	if (uap->flag & ~(AT_REMOVEDIR | AT_REMOVEDIR_DATALESS | AT_SYSTEM_DISCARDED | AT_NODELETEBUSY | AT_WALK))
		return (EINVAL);
	AUDIT_ARG(fd, uap->fd);
	if (uap->flag & (AT_REMOVEDIR | AT_REMOVEDIR_DATALESS))
		return (rmdir_from(ctx, uap->fd, uap->path, uap->flag));
	NDINIT(&nd, DELETE, AUDITVNPATH1, UIO_USERSPACE, uap->path, ctx);
	namei_from(&nd, uap->fd, uap->flag);
	return (unlink1(ctx, &nd, (uap->flag & AT_NODELETEBUSY) != 0));
}

int
readlinkat(proc_t p, struct readlinkat_args *uap, int32_t *retval)
{
	if (uap->bufsize > INT32_MAX)
		return (EINVAL);
	AUDIT_ARG(fd, uap->fd);
	return (readlink_from(p, uap->fd, uap->path, uap->buf, (int)uap->bufsize, retval));
}

int
symlinkat(proc_t p, struct symlinkat_args *uap, __unused int32_t *retval)
{
	AUDIT_ARG(fd, uap->fd);
	return (symlink_from(p, uap->path1, uap->fd, uap->path2));
}

int
mkdirat(proc_t p, struct mkdirat_args *uap, __unused int32_t *retval)
{
	AUDIT_ARG(fd, uap->fd);
	return (mkdir_from(p, uap->fd, uap->path, uap->mode));
}

int
mkfifoat(proc_t p, struct mkfifoat_args *uap, __unused int32_t *retval)
{
	AUDIT_ARG(fd, uap->fd);
	return (mkfifo_from(p, uap->fd, uap->path, uap->mode));
}

/*
 * mknod(2) also makes the marks of bad sectors and whiteouts; the newer call makes devices and pipes only.
 */
int
mknodat(proc_t p, struct mknodat_args *uap, __unused int32_t *retval)
{
	int type = uap->mode & S_IFMT;

	AUDIT_ARG(fd, uap->fd);
	if (type == S_IFMT || type == S_IFWHT) {
		int error = suser(kauth_cred_get(), &p->p_acflag);

		return (error ? error : EINVAL);
	}
	return (mknod_from(p, uap->fd, uap->path, uap->mode, uap->dev));
}
