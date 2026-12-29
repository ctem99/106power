/*
 * getattrlistat, setattrlistat and getattrlistbulk, under the numbers (476, 524, 461) and with the arguments, answers
 * and errors of xnu-12377.121.6, bsd/vfs/vfs_attrlist.c (106power). The attributes themselves are read and written by
 * getattrlist_vp() and setattrlist_internal() of this kernel's bsd/vfs/vfs_attrlist.c.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/namei.h>
#include <sys/kernel.h>
#include <sys/vnode_internal.h>
#include <sys/file_internal.h>
#include <sys/proc_internal.h>
#include <sys/dirent.h>
#include <sys/attr.h>
#include <sys/kauth.h>
#include <sys/uio_internal.h>
#include <sys/fcntl.h>
#include <sys/malloc.h>
#include <sys/sysproto.h>
#include <kern/kalloc.h>
#include <vfs/vfs_from.h>
#include <security/audit/audit.h>
#if CONFIG_MACF
#include <security/mac_framework.h>
#endif

#define ATTR_MAX_BUFFER		8192	/* of one entry; the same as in vfs_attrlist.c */


/* the file of a path and its FSOPT_ options, with an iocount */
static int
attr_namei(vfs_context_t ctx, int fd, user_addr_t path, uint32_t options, vnode_t *vpp)
{
	struct nameidata nd;
	int error, at = 0;

	if (options & FSOPT_NOFOLLOW_ANY)
		at |= AT_SYMLINK_NOFOLLOW_ANY;
	if (options & FSOPT_RESOLVE_BENEATH)
		at |= AT_RESOLVE_BENEATH;
	if (options & FSOPT_UNIQUE)
		at |= AT_UNIQUE;
	NDINIT(&nd, LOOKUP, NOTRIGGER | AUDITVNPATH1 |
	    ((options & (FSOPT_NOFOLLOW | FSOPT_NOFOLLOW_ANY)) ? NOFOLLOW : FOLLOW), UIO_USERSPACE, path, ctx);
	namei_from(&nd, fd, at);
	if ((error = namei(&nd)) != 0)
		return (error);
	*vpp = nd.ni_vp;
	nameidone(&nd);
	return (0);
}

int
getattrlistat(proc_t p, struct getattrlistat_args *uap, __unused int32_t *retval)
{
	vfs_context_t ctx = vfs_context_current();
	struct getattrlist_args ap;
	struct attrlist al;
	vnode_t vp;
	int error;

	AUDIT_ARG(fd, uap->fd);
	/* a request that cannot be read is told before a path that is not found */
	if ((error = copyin(uap->alist, &al, sizeof (al))) != 0)
		return (error);
	if ((error = attr_namei(ctx, uap->fd, uap->path, (uint32_t)uap->options, &vp)) != 0)
		return (error);
	bzero(&ap, sizeof (ap));
	ap.alist = uap->alist;
	ap.attributeBuffer = uap->attributeBuffer;
	ap.bufferSize = uap->bufferSize;
	ap.options = uap->options;
	error = getattrlist_internal(vp, &ap, p, ctx);
	vnode_put(vp);
	return (error);
}

int
setattrlistat(proc_t p, struct setattrlistat_args *uap, __unused int32_t *retval)
{
	vfs_context_t ctx = vfs_context_current();
	struct setattrlist_args ap;
	vnode_t vp;
	int error;

	AUDIT_ARG(fd, uap->fd);
	if ((error = attr_namei(ctx, uap->fd, uap->path, uap->options, &vp)) != 0)
		return (error);
	bzero(&ap, sizeof (ap));
	ap.alist = uap->alist;
	ap.attributeBuffer = uap->attributeBuffer;
	ap.bufferSize = uap->bufferSize;
	ap.options = uap->options;
	error = setattrlist_internal(vp, &ap, p, ctx);
	vnode_put(vp);
	return (error);
}

/*
 * What a descriptor keeps of the folder it is open on between two calls of getattrlistbulk: the entries read from the
 * file system and not yet given out, and where the next ones start. Made at the first call, freed with the last
 * descriptor of the open file (kern_descrip.c, fg_free).
 */
struct fd_dir {
	lck_mtx_t	fd_lock;	/* one call at a time walks */
	caddr_t		fd_buf;
	size_t		fd_alloc;	/* size of fd_buf */
	size_t		fd_valid;	/* bytes of it that are entries */
	size_t		fd_done;	/* bytes of them given out */
	off_t		fd_next;	/* where the file system goes on */
	int		fd_eof;		/* it has nothing after them */
};

#define FD_DIR_START	((size_t)4096)
#define FD_DIR_MAX	((size_t)65536)		/* a file system that wants more at once has answered with an error */

static lck_grp_t *fd_dir_grp;

static struct fd_dir *
fd_dir_get(struct fileglob *fg)
{
	struct fd_dir *fd;

	if (fg->fg_dir != NULL)
		return (fg->fg_dir);
	if (fd_dir_grp == NULL) {
		lck_grp_t *grp = lck_grp_alloc_init("getattrlistbulk", LCK_GRP_ATTR_NULL);

		if (!OSCompareAndSwapPtr(NULL, grp, (void * volatile *)&fd_dir_grp))
			lck_grp_free(grp);
	}
	MALLOC(fd, struct fd_dir *, sizeof (*fd), M_TEMP, M_WAITOK | M_ZERO);
	if (fd == NULL)
		return (NULL);
	lck_mtx_init(&fd->fd_lock, fd_dir_grp, LCK_ATTR_NULL);
	if (!OSCompareAndSwapPtr(NULL, fd, (void * volatile *)&fg->fg_dir)) {
		lck_mtx_destroy(&fd->fd_lock, fd_dir_grp);
		FREE(fd, M_TEMP);
	}
	return (fg->fg_dir);
}

static void
fd_dir_rewind(struct fd_dir *fd)
{
	if (fd->fd_buf != NULL)
		FREE(fd->fd_buf, M_TEMP);
	fd->fd_buf = NULL;
	fd->fd_alloc = fd->fd_valid = fd->fd_done = 0;
	fd->fd_next = 0;
	fd->fd_eof = 0;
}

void
fd_dir_free(struct fileglob *fg)
{
	struct fd_dir *fd = fg->fg_dir;

	if (fd == NULL)
		return;
	fg->fg_dir = NULL;
	fd_dir_rewind(fd);
	lck_mtx_destroy(&fd->fd_lock, fd_dir_grp);
	FREE(fd, M_TEMP);
}

/*
 * The next entry, which stays the next one until fd_dir_step(); NULL at the end of the folder.
 */
static int
fd_dir_entry(vfs_context_t ctx, vnode_t dvp, struct fd_dir *fd, struct direntry **dpp)
{
	char uio_buf[UIO_SIZEOF(1)];
	size_t size = fd->fd_alloc ? fd->fd_alloc : FD_DIR_START;
	uio_t uio;
	int error, eof, n;

	*dpp = NULL;
	while (fd->fd_done >= fd->fd_valid) {
		if (fd->fd_eof)
			return (0);
		if (fd->fd_buf == NULL) {
			MALLOC(fd->fd_buf, caddr_t, size, M_TEMP, M_WAITOK);
			if (fd->fd_buf == NULL)
				return (ENOMEM);
			fd->fd_alloc = size;
		}
		uio = uio_createwithbuffer(1, fd->fd_next, UIO_SYSSPACE, UIO_READ, uio_buf, sizeof (uio_buf));
		uio_addiov(uio, CAST_USER_ADDR_T(fd->fd_buf), fd->fd_alloc);
		eof = n = 0;
		error = vnode_readdir64(dvp, uio, VNODE_READDIR_EXTENDED, &eof, &n, ctx);
		fd->fd_done = 0;
		fd->fd_valid = error ? 0 : fd->fd_alloc - (size_t)uio_resid(uio);
		if (fd->fd_valid != 0) {
			fd->fd_next = uio_offset(uio);
			fd->fd_eof = eof;
		} else if (!eof && fd->fd_alloc < FD_DIR_MAX) {
			/* some file systems answer from a certain size on only */
			size = 2 * fd->fd_alloc;
			FREE(fd->fd_buf, M_TEMP);
			fd->fd_buf = NULL;
			fd->fd_alloc = 0;
		} else {
			if (error)
				return (error);
			fd->fd_eof = 1;
		}
	}
	*dpp = (struct direntry *)(fd->fd_buf + fd->fd_done);
	return (0);
}

static void
fd_dir_step(struct fd_dir *fd)
{
	struct direntry *dp = (struct direntry *)(fd->fd_buf + fd->fd_done);

	fd->fd_done = dp->d_reclen ? fd->fd_done + dp->d_reclen : fd->fd_valid;
}

/* what the entry itself tells: these are given to who may list the folder; all others need the right to search it */
#define LIST_DIR_ATTRS	(ATTR_CMN_NAME | ATTR_CMN_OBJTYPE | ATTR_CMN_FILEID | ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_ERROR)

/* less room than this holds no entry */
#define ENTRY_MIN	(sizeof (uint32_t) + sizeof (attribute_set_t) + sizeof (attrreference_t))

/*
 * Attributes of the entries of a folder, as many as fit: the number of entries is returned, 0 at the end, ERANGE where
 * not even one fits. Each entry is what getattrlistat with FSOPT_NOFOLLOW gives for it, padded to a multiple of 8.
 * "." and ".." are left out, and an entry that has gone since the folder was read. The folder is the open one: its
 * name plays no part.
 */
int
getattrlistbulk(proc_t p, struct getattrlistbulk_args *uap, int32_t *retval)
{
	vfs_context_t ctx = vfs_context_current();
	struct getattrlist_args ap;
	struct fileproc *fp;
	struct fd_dir *fd;
	struct attrlist al;
	struct direntry *dp = NULL;
	vnode_t dvp, vp;
	kauth_action_t action;
	user_addr_t to = uap->attributeBuffer;
	user_size_t room = uap->bufferSize;
	caddr_t buf = NULL;
	u_long options = (u_long)(uint32_t)uap->options | FSOPT_ATTR_CMN_EXTENDED | FSOPT_REPORT_FULLSIZE;
	int count = 0, error;

	AUDIT_ARG(fd, uap->dirfd);
	*retval = 0;
	if ((error = fp_getfvp(p, uap->dirfd, &fp, &dvp)) != 0)
		return (error);
	if ((fp->f_fglob->fg_flag & FREAD) == 0) {
		error = EBADF;
		goto drop;
	}
	if ((error = vnode_getwithref(dvp)) != 0)
		goto drop;
	if (dvp->v_type != VDIR) {
		error = ENOTDIR;
		goto put;
	}
#if CONFIG_MACF
	error = mac_file_check_change_offset(vfs_context_ucred(ctx), fp->f_fglob);
	if (error)
		goto put;
#endif
	if ((error = copyin(uap->alist, &al, sizeof (al))) != 0)
		goto put;
	if (al.volattr != 0 || (al.commonattr & ATTR_BULK_REQUIRED) != ATTR_BULK_REQUIRED ||
	    al.bitmapcount != ATTR_BIT_MAP_COUNT || room == 0) {
		error = EINVAL;
		goto put;
	}
#if CONFIG_MACF
	if ((error = mac_vnode_check_readdir(ctx, dvp)) != 0)
		goto put;
#endif
	action = KAUTH_VNODE_LIST_DIRECTORY;
	if ((al.commonattr & ~LIST_DIR_ATTRS) || al.fileattr || al.dirattr)
		action |= KAUTH_VNODE_SEARCH;
	if ((error = vnode_authorize(dvp, NULL, action, ctx)) != 0)
		goto put;

	MALLOC(buf, caddr_t, ATTR_MAX_BUFFER + 8, M_TEMP, M_WAITOK);
	if (buf == NULL || (fd = fd_dir_get(fp->f_fglob)) == NULL) {
		error = ENOMEM;
		goto put;
	}
	lck_mtx_lock(&fd->fd_lock);
	/* lseek(2) to the start begins anew */
	if (fp->f_fglob->fg_offset == 0)
		fd_dir_rewind(fd);

	while (room > ENTRY_MIN) {
		struct nameidata nd;
		uint32_t len, pad;

		error = fd_dir_entry(ctx, dvp, fd, &dp);
		if (error || dp == NULL)
			break;
		if (dp->d_reclen == 0 || dp->d_ino == 0 || dp->d_namlen == 0 ||
		    (dp->d_name[0] == '.' && (dp->d_namlen == 1 || (dp->d_namlen == 2 && dp->d_name[1] == '.')))) {
			fd_dir_step(fd);
			continue;
		}
		dp->d_name[dp->d_namlen] = '\0';	/* room for it is in every entry (sys/dirent.h) */

		/*
		 * What is mounted on an entry is not entered: the attributes are those of the folder beneath, as a
		 * file system that answers by itself would give them.
		 */
		NDINIT(&nd, LOOKUP, NOTRIGGER | NOFOLLOW | NOCROSSMOUNT | USEDVP | AUDITVNPATH1, UIO_SYSSPACE,
		    CAST_USER_ADDR_T(dp->d_name), ctx);
		nd.ni_dvp = dvp;
		if (namei(&nd) != 0) {
			fd_dir_step(fd);
			continue;
		}
		vp = nd.ni_vp;
		nameidone(&nd);

		bzero(&ap, sizeof (ap));
		ap.attributeBuffer = CAST_USER_ADDR_T(buf);
		ap.bufferSize = ATTR_MAX_BUFFER;
		ap.options = options;
		error = getattrlist_vp(vp, &ap, &al, dp->d_name, p, ctx);
		if (error) {
			getattrlist_error(vp, &al, options, buf, ATTR_MAX_BUFFER, error, dp->d_name, p);
			error = 0;
		}
		vnode_put(vp);

		len = *(uint32_t *)buf;
		if (len > room || len > ATTR_MAX_BUFFER)
			break;		/* the first entry of the next call */
		/* the last entry goes without its padding where that does not fit */
		pad = roundup(len, 8) - len;
		if (len + pad <= room) {
			bzero(buf + len, pad);
			len += pad;
			*(uint32_t *)buf = len;
		}
		if ((error = copyout(buf, to, len)) != 0)
			break;
		to += len;
		room -= len;
		count++;
		fd_dir_step(fd);
	}
	if (count) {
		/* not 0, whatever offsets the file system counts with */
		fp->f_fglob->fg_offset = fd->fd_next ? fd->fd_next : 1;
		*retval = count;
		error = 0;
	} else if (error == 0 && (dp != NULL || (room <= ENTRY_MIN && !(fd->fd_eof && fd->fd_done >= fd->fd_valid)))) {
		error = ERANGE;
	}
	lck_mtx_unlock(&fd->fd_lock);
put:
	vnode_put(dvp);
	if (buf != NULL)
		FREE(buf, M_TEMP);
drop:
	(void) fp_drop(p, uap->dirfd, fp, 0);
	return (error);
}
