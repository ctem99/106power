/*
 * The table of bsd/sys/sysent_later.h, with the numbers of xnu-12377.121.6, bsd/kern/syscalls.master (106power).
 */
#define __INIT_SYSENT_C__
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/types.h>
#include <sys/sysent.h>
#include <sys/sysproto.h>
extern struct sysent sysent[];
#include <sys/sysent_later.h>

#define AC(name)	(sizeof (struct name) / sizeof (syscall_arg_t))

const struct sysent_later sysent_later[] = {
	{ 430, { AC(fileport_makeport_args), 0, 0, (sy_call_t *)fileport_makeport, munge_ww, munge_dd, _SYSCALL_RET_INT_T, 8 } },
	{ 431, { AC(fileport_makefd_args), 0, 0, (sy_call_t *)fileport_makefd, munge_w, munge_d, _SYSCALL_RET_INT_T, 4 } },
};
const int nsysent_later = sizeof (sysent_later) / sizeof (sysent_later[0]);
