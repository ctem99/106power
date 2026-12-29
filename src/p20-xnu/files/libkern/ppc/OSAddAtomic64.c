/*
 * OSAddAtomic64 for the 32-bit kernel (106power): the counters of pages have 64 bits in both kernels, and a processor of 32
 * bits (a G4) has no instruction that adds to one in one step. The 64-bit kernel has it in OSAtomic.s.
 */
#ifndef __LP64__

#include <libkern/OSAtomic.h>
#include <ppc/machine_routines.h>

#define LOCKS	16	/* each in a cache line of its own */

static struct { volatile UInt32 taken; UInt32 pad[31]; } locks[LOCKS] __attribute__((aligned(128)));

SInt64
OSAddAtomic64(SInt64 amount, volatile SInt64 *address)
{
	volatile UInt32 *lock = &locks[((unsigned long)address >> 3) % LOCKS].taken;
	boolean_t was = ml_set_interrupts_enabled(FALSE);
	SInt64 before;

	while (!OSCompareAndSwap(0, 1, lock))
		continue;
	__asm__ volatile("isync");
	before = *address;
	*address = before + amount;
	__asm__ volatile("sync");
	*lock = 0;
	(void) ml_set_interrupts_enabled(was);
	return (before);
}

#endif /* !__LP64__ */
