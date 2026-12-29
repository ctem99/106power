/*
 * Small calls of later xnu, and the record of calls this kernel refuses (106power).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/proc_internal.h>
#include <sys/malloc.h>
#include <sys/random.h>
#include <sys/sysproto.h>
#include <sys/syscall.h>

/*
 * getentropy, 500 of xnu-12377.121.6 (bsd/dev/random/randomdev.c): at most 256 bytes at once.
 */
int
getentropy(__unused proc_t p, struct getentropy_args *uap, __unused int32_t *retval)
{
	char buffer[256];
	int error;

	if (uap->size > sizeof (buffer))
		return (EINVAL);
	read_random(buffer, (u_int)uap->size);
	error = copyout(buffer, uap->buffer, uap->size);
	bzero(buffer, sizeof (buffer));
	return (error);
}

/*
 * Each program, by its name, is told of once for each number it calls in vain, whatever number of processes run it.
 * The list ends at REFUSED_MOST: names are the programs' own, and could be made without end.
 */
#define REFUSED_HASH	64
#define REFUSED_MOST	4096

struct refused {
	struct refused	*next;
	unsigned int	number;
	char		name[MAXCOMLEN + 1];
};

static struct refused *refused[REFUSED_HASH];
static int nrefused;

/* called under proc_list_lock */
static struct refused *
refused_find(unsigned int number, const char *name)
{
	struct refused *r;

	for (r = refused[number % REFUSED_HASH]; r != NULL; r = r->next)
		if (r->number == number && strncmp(r->name, name, sizeof (r->name)) == 0)
			break;
	return (r);
}

void
syscall_refused(proc_t p)
{
	unsigned int number = unix_syscall_number();
	struct refused *r;

	proc_list_lock();
	r = refused_find(number, p->p_comm);
	proc_list_unlock();
	if (r != NULL || nrefused >= REFUSED_MOST)
		return;
	MALLOC(r, struct refused *, sizeof (*r), M_TEMP, M_WAITOK | M_ZERO);
	if (r == NULL)
		return;
	r->number = number;
	strlcpy(r->name, p->p_comm, sizeof (r->name));
	proc_list_lock();
	if (refused_find(number, r->name) != NULL) {	/* another thread was faster */
		proc_list_unlock();
		FREE(r, M_TEMP);
		return;
	}
	r->next = refused[number % REFUSED_HASH];
	refused[number % REFUSED_HASH] = r;
	nrefused++;
	proc_list_unlock();
	printf("%s[%d]: system call %u is not in this kernel (%s-bit program)\n", p->p_comm, p->p_pid, number,
	    IS_64BIT_PROCESS(p) ? "64" : "32");
}

/* the entry of a number that later xnu has and this kernel has not: an error, and no signal as from nosys() */
int
enosys_later(proc_t p, __unused void *uap, __unused int32_t *retval)
{
	syscall_refused(p);
	return (ENOSYS);
}
