/*
 * Where the processors' time goes (osfmk/ppc/measure.h), for the superuser:
 *   kern.measure_start	written: 0 ends it, 1 starts it by cycles, 2 by the timer; read: what runs
 *   kern.measure_cycles	cycles from one sample to the next, before the start
 *   kern.measure_processors	how many processors the last start reached
 *   kern.measure_lost	samples without a place
 *   kern.measure_samples	the entries, struct measured, of all processors
 *   kern.measure_bind	written: the thread that writes runs on this processor only, -1 on any
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/kauth.h>
#include <sys/proc_internal.h>
#include <sys/sysctl.h>

/* Of osfmk/ppc/measure.h, which is no exported header */
#define MEASURE_CYCLES	1
#define MEASURE_TIMER	2
#define MEASURED		40				/* The size of a struct measured */
extern volatile int	measure_mode;
extern int			measure_start(int mode, uint32_t cycles);
extern void			measure_stop(void);
extern uint64_t		measure_next(uint64_t number, void *to);
extern uint64_t		measure_lost(void);
extern int			measure_bind(int cpu);

static int	measure_period = 3500000;		/* A thousandth of a second of a POWER8 of 3.5 GHz */
static int	measure_processors;

static int
sysctl_measure_start(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int value = measure_mode, changed, error;

	if ((error = sysctl_io_number(req, value, sizeof(value), &value, &changed)) || !changed)
		return error;
	if ((error = suser(kauth_cred_get(), &current_proc()->p_acflag)))
		return error;
	if (value == 0)
		measure_stop();
	else if (value == MEASURE_CYCLES || value == MEASURE_TIMER)
		measure_processors = measure_start(value, measure_period);
	else
		return EINVAL;
	return 0;
}

static int
sysctl_measure_lost(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	return sysctl_io_number(req, (long long)measure_lost(), sizeof(uint64_t), NULL, NULL);
}

static int
sysctl_measure_samples(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	uint64_t m[MEASURED / 8];
	uint64_t number;
	int error = suser(kauth_cred_get(), &current_proc()->p_acflag);

	for (number = 0; error == 0 && (number = measure_next(number, m)) != 0;)
		error = SYSCTL_OUT(req, m, sizeof(m));
	return error;
}

static int
sysctl_measure_bind(__unused struct sysctl_oid *oidp, __unused void *arg1, __unused int arg2, struct sysctl_req *req)
{
	int value = -1, changed, error;

	if ((error = sysctl_io_number(req, value, sizeof(value), &value, &changed)) || !changed)
		return error;
	if ((error = suser(kauth_cred_get(), &current_proc()->p_acflag)))
		return error;
	return measure_bind(value) ? 0 : EINVAL;
}

SYSCTL_PROC(_kern, OID_AUTO, measure_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, sysctl_measure_start, "I", "1 by cycles, 2 by the timer, 0 off");
SYSCTL_INT(_kern, OID_AUTO, measure_cycles, CTLFLAG_RW | CTLFLAG_LOCKED, &measure_period, 0, "Cycles between two samples");
SYSCTL_INT(_kern, OID_AUTO, measure_processors, CTLFLAG_RD | CTLFLAG_LOCKED, &measure_processors, 0, "Processors the last start reached");
SYSCTL_PROC(_kern, OID_AUTO, measure_lost, CTLTYPE_QUAD | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_measure_lost, "Q", "Samples without a place");
SYSCTL_PROC(_kern, OID_AUTO, measure_samples, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED, NULL, 0, sysctl_measure_samples, "S,measured", "The samples");
SYSCTL_PROC(_kern, OID_AUTO, measure_bind, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, NULL, 0, sysctl_measure_bind, "I", "Where the thread that writes runs");
