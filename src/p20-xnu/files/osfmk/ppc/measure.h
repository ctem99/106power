/*
 * Where the processors' time goes, asked of all of them at once (kern.measure_*, bsd/dev/ppc/measure_sysctl.c; read by
 * src/p20-measure/programs/measure.c).  Off until it is started: then each place below costs one load and one branch.
 *
 * Every processor counts its cycles in PMC1 and is interrupted when so many are over.  SIAR then holds the instruction that ran,
 * also when interruptions were off and the interruption itself had to wait (Power ISA 2.07B, Book III-S, 9.4 and 9.5): so
 * a wait for a hash table's lock, a tlbie or a ptesync is seen, which no timer interruption can see.  Where SIAR stays 0,
 * as in QEMU 11.1.4, the place of the interruption stands for it.
 *
 * Beside that, each sleep on a mutex or a read-write lock is counted by its caller, with its time.
 */

#ifndef _PPC_MEASURE_H_
#define _PPC_MEASURE_H_

#include <stdint.h>

#define MEASURE_KERNEL	1		/* A sample in the kernel */
#define MEASURE_USER	2		/* One in a program; no place is kept */
#define MEASURE_IDLE	3		/* One in an idle thread */
#define MEASURE_MUTEX	4		/* Sleeps on a mutex */
#define MEASURE_RW		5		/* Sleeps on a read-write lock */

#define MEASURE_CYCLES	1		/* Started by the cycles of PMC1 */
#define MEASURE_TIMER	2		/* Started by the timer interruptions there are: a processor without PMC1's */

struct measured {				/* The programs know this form: 40 bytes, big-endian */
	uint64_t	place;			/* The instruction */
	uint64_t	caller;			/* LR when the interruption came at the same place, else where the interruption came */
	uint64_t	lock;			/* The lock's address when a lock's own code was interrupted; else 0 */
	uint64_t	ticks;			/* Of the time base, for sleeps */
	uint32_t	count;
	uint16_t	cpu;
	uint16_t	kind;
};

struct savearea;

extern volatile int	measure_mode;		/* 0: off */
extern int			measure_start(int mode, uint32_t cycles);	/* How many processors measure; 0: no memory */
extern void			measure_stop(void);
/* The next entry at or after this number that holds something, copied; returns the number after it, 0 at the end */
extern uint64_t		measure_next(uint64_t number, struct measured *to);
extern uint64_t		measure_lost(void);		/* Samples that found their processor's table full */
extern int			measure_interruption(struct savearea *ssp);	/* 1 when it was the measurement's */
extern void			measure_timer(struct savearea *ssp);
extern void			measure_slept(int kind, const void *lock, const void *caller, uint64_t since);
extern int			measure_bind(int cpu);		/* The thread that asks runs on this processor only; -1: on any */

#endif /* _PPC_MEASURE_H_ */
