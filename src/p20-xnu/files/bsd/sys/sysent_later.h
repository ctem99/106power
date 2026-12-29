/*
 * Calls whose number means another call to programs of this kernel's time (106power). A task of later programs finds
 * them before sysent[]; sysent[] itself has the calls of every other number for all programs.
 */
#ifndef _SYS_SYSENT_LATER_H_
#define _SYS_SYSENT_LATER_H_

#ifdef BSD_KERNEL_PRIVATE

#include <sys/sysent.h>
#include <sys/sysproto.h>

/* an argument as sysproto.h lays it out, whose own macros end with it: 8 bytes, the value where its byte order has it */
#if BYTE_ORDER == BIG_ENDIAN
#define LATER_ARG(type, name)	char name##_l_[sizeof (syscall_arg_t) - sizeof (type)]; type name
#else
#define LATER_ARG(type, name)	type name; char name##_r_[sizeof (syscall_arg_t) - sizeof (type)]
#endif

struct sysent_later {
	int		number;
	struct sysent	call;
};

extern const struct sysent_later sysent_later[];	/* in the order of the numbers */
extern const int nsysent_later;

/* 430 and 431, bsd/kern/kern_descrip.c */
struct fileport_makeport_args {
	LATER_ARG(int, fd);
	LATER_ARG(user_addr_t, portnamep);
};
struct fileport_makefd_args {
	LATER_ARG(mach_port_name_t, port);
};
int	fileport_makeport(struct proc *p, struct fileport_makeport_args *uap, int32_t *retval);
int	fileport_makefd(struct proc *p, struct fileport_makefd_args *uap, int32_t *retval);

#endif /* BSD_KERNEL_PRIVATE */

#endif /* !_SYS_SYSENT_LATER_H_ */
