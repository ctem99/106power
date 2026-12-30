/*
 * Where the processors' time goes (ppc/measure.h).
 */

#include <mach/mach_types.h>
#include <mach/machine.h>
#include <kern/kalloc.h>
#include <kern/processor.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <ppc/exception.h>
#include <ppc/lowglobals.h>
#include <ppc/machine_routines.h>
#include <ppc/mappings.h>
#include <ppc/proc_reg.h>
#include <ppc/savearea.h>
#include <ppc/cpu_internal.h>
#include <ppc/machine_host.h>
#include <ppc/properties.h>
#include <ppc/measure.h>
#include <vm/vm_kern.h>

/* The bits of MMCR0 (Power ISA 2.07B, Book III-S, 9.4.4) */
#define MMCR0_FC		0x80000000ULL		/* The counters stand */
/* A counter below zero is an alert; it ends PMAE, and with it what changes SIAR.  The bit that also stops the counters then, FCECE, is not
 * set: it brings nothing here, and QEMU 11.1.4 computes the state of a processor that runs from another thread for it */
#define MMCR0_PMAE		0x04000000ULL
#define MMCR0_PMC1CE	0x00008000ULL		/* PMC1 can make one */
#define MMCR0_PMAO		0x00000080ULL		/* There was one */
/* PMC1 counts cycles: event 0x1E in its byte of MMCR1 (Linux arch/powerpc/perf/power8-events-list.h PM_CYC, isa207-common.h
 * MMCR1_PMCSEL_SHIFT) */
#define MMCR1_CYCLES	(0x1EULL << 24)

/* The registers by mtspr's numbers (table 9.4): 785 MMCR2, 786 MMCRA, 787 PMC1, 795 MMCR0, 796 SIAR, 798 MMCR1 */

#define ROOM			2048				/* Entries of a processor, a power of two */

struct table {
	struct measured	entry[ROOM];
	uint64_t		lost;
	uint64_t		unused[15];
};

volatile int			measure_mode;
static struct table		*tables;			/* By the processor's number; kept once it is there */
static unsigned int		table_cpus;
static uint32_t			measure_cycles;
static uint32_t			measure_ready;		/* How many processors have started */

/* The locks' own code, by the order of hw_lock.s */
extern char	hw_lock_bit_[] __asm__("_hw_lock_bit"), hw_lock_unlock_[] __asm__("_hw_lock_unlock");
extern char	hw_lock_mbits_[] __asm__("_hw_lock_mbits"), hw_cpu_sync_[] __asm__("_hw_cpu_sync");
extern char	hw_dequeue_atomic_[] __asm__("_hw_dequeue_atomic"), lck_mtx_assert_[] __asm__("_lck_mtx_assert");
extern char	lck_spin_lock_[] __asm__("_lck_spin_lock"), lck_spin_try_lock_[] __asm__("_lck_spin_try_lock");
/* What of locks_ppc.c takes an interlock lies between these two, as the compiler puts them */
extern char	lck_rw_ext_backtrace_[] __asm__("_lck_rw_ext_backtrace"), lck_rw_lock_exclusive_ext_[] __asm__("_lck_rw_lock_exclusive_ext");
extern char	enable_preemption_[] __asm__("__enable_preemption_no_check");

#define WITHIN(place, from, to)	((place) >= (uintptr_t)(from) && (place) < (uintptr_t)(to))

static void
arm(void)
{
	uint64_t cycles = measure_cycles + (host_time() & 0x7FFF);	/* Not in step with what a loop does */

	HOST_SPR_PUT(795, MMCR0_FC);
	HOST_SPR_PUT(787, 0x80000000ULL - cycles);
	HOST_SPR_PUT(796, 0);
	__asm__ volatile("isync");
	HOST_SPR_PUT(795, MMCR0_PMAE | MMCR0_PMC1CE);
	__asm__ volatile("isync");
}

/* On each processor, with interruptions off */
static void
each_starts(__unused uintptr_t parm)
{
	if (measure_mode == MEASURE_CYCLES) {
		HOST_SPR_PUT(795, MMCR0_FC);
		HOST_SPR_PUT(798, MMCR1_CYCLES);
		HOST_SPR_PUT(786, 0);				/* MMCRA: any instruction, continuously */
		HOST_SPR_PUT(785, 0);				/* MMCR2: counted in every state */
		arm();
	}
	(void)hw_atomic_add(&measure_ready, 1);
}

static void
each_stops(__unused uintptr_t parm)
{
	HOST_SPR_PUT(795, MMCR0_FC);
	__asm__ volatile("isync");
}

static uint32_t	all_done;

extern int32_t	cpu_broadcast(uint32_t *synch, void (*func)(uintptr_t), uintptr_t parm);

static void
broadcast_to(uintptr_t what)
{
	if (what)
		each_starts(0);
	else
		each_stops(0);
	if (hw_atomic_sub(&all_done, 1) == 0)
		thread_wakeup((event_t)&all_done);
}

static void
on_all(uintptr_t what)
{
	boolean_t before;

	disable_preemption();
	before = ml_set_interrupts_enabled(FALSE);
	if (what)
		each_starts(0);
	else
		each_stops(0);
	(void)ml_set_interrupts_enabled(before);
	enable_preemption();
	(void)cpu_broadcast(&all_done, broadcast_to, what);
}

int
measure_start(int mode, uint32_t cycles)
{
	if (measure_mode)
		measure_stop();
	if (mode == MEASURE_CYCLES && !(lowGlo.lgProperties & prHypervisor))
		mode = MEASURE_TIMER;				/* Not these registers */
	if (tables == NULL) {
		vm_offset_t room;
		unsigned int cpus = host_cpus();

		if (kmem_alloc(kernel_map, &room, round_page(cpus * sizeof(struct table))) != KERN_SUCCESS)
			return 0;
		table_cpus = cpus;
		tables = (struct table *)room;
	}
	bzero((void *)tables, table_cpus * sizeof(struct table));
	measure_cycles = cycles < 100000 ? 100000 : cycles > 0x40000000 ? 0x40000000 : cycles;
	measure_ready = 0;
	measure_mode = mode;
	host_order();
	on_all(1);
	return measure_ready;
}

void
measure_stop(void)
{
	if (measure_mode == 0)
		return;
	if (measure_mode == MEASURE_CYCLES)
		on_all(0);
	measure_mode = 0;
	host_order();
}

/* Interruptions are off: a processor's table is its own */
static void
note(int kind, uint64_t place, uint64_t caller, uint64_t lock, uint64_t ticks)
{
	unsigned int cpu = cpu_number(), i, tried;
	struct table *t = &tables[cpu];
	struct measured *m;

	i = (unsigned int)((place >> 2) * 31 + (caller >> 2) * 17 + (lock >> 3) * 7 + kind);
	i ^= i >> 11;
	for (tried = 0; tried < 64; tried++, i++) {
		m = &t->entry[i & (ROOM - 1)];
		if (m->count == 0) {
			m->place = place;
			m->caller = caller;
			m->lock = lock;
			m->kind = kind;
			m->cpu = cpu;
		} else if (m->place != place || m->caller != caller || m->lock != lock || m->kind != kind)
			continue;
		m->ticks += ticks;
		m->count++;
		return;
	}
	t->lost++;
}

/* The end of a hold of interruptions or of preemption, where interruptions come that waited; behind ml_set_interrupts_enabled lies what it calls */
static int
ends_hold(uint64_t at)
{
	return WITHIN(at, enable_preemption_, get_preemption_level) || at - (uintptr_t)ml_set_interrupts_enabled < 0x100;
}

static void
sample(uint64_t place, struct savearea *ssp)
{
	uint64_t at = ssp->save_srr0, caller, lock = 0;

	if (USER_MODE(ssp->save_srr1)) {
		note(MEASURE_USER, 0, 0, 0, 0);
		return;
	}
	if (current_thread()->state & TH_IDLE) {
		note(MEASURE_IDLE, 0, 0, 0, 0);
		return;
	}
	if (place == 0)
		place = at;
	/* A wait that lets interruptions in is interrupted where it waits, some instructions on */
		if (at - place + 256 >= 512) {
		/* The interruption came where they were let in again: when that is what ends a hold, who called it tells more */
				if (ends_hold(at)) {
			uint64_t frame = *(uint64_t *)ssp->save_r1;
			int depth;

			at = ssp->save_lr;
			for (depth = 0; depth < 4 && ends_hold(at) && frame - ssp->save_r1 < 4096; depth++) {
				at = *(uint64_t *)(frame + 16);
				frame = *(uint64_t *)frame;
			}
		}
		note(MEASURE_KERNEL, place, at, 0, 0);
		return;
	}
	caller = ssp->save_lr;
	if (WITHIN(at, hw_lock_bit_, hw_lock_unlock_) || WITHIN(at, lck_spin_lock_, lck_spin_try_lock_))
		lock = ssp->save_r5;
	else if (WITHIN(at, hw_lock_mbits_, hw_cpu_sync_) || WITHIN(at, hw_dequeue_atomic_, lck_mtx_assert_))
		lock = ssp->save_r3;
	if (WITHIN(at, hw_dequeue_atomic_, lck_mtx_assert_) && WITHIN(caller, hw_dequeue_atomic_, lck_mtx_assert_))
		caller = ssp->save_r12;					/* A mutex called its own wait */
	else if (lock && (WITHIN(caller, hw_dequeue_atomic_, lck_mtx_assert_) || WITHIN(caller, lck_rw_ext_backtrace_, lck_rw_lock_exclusive_ext_)))
		caller = *(uint64_t *)(*(uint64_t *)ssp->save_r1 + 16);	/* It takes its interlock, with a frame: LR is in the one before */
	note(MEASURE_KERNEL, place, caller, lock, 0);
}

int
measure_interruption(struct savearea *ssp)
{
	if (measure_mode != MEASURE_CYCLES) {
		if (!(lowGlo.lgProperties & prHypervisor) || !(HOST_SPR_GET(795) & MMCR0_PMAO))
			return 0;
		HOST_SPR_PUT(795, MMCR0_FC);				/* It came after the end */
		return 1;
	}
	sample(HOST_SPR_GET(796), ssp);
	arm();
	return 1;
}

void
measure_timer(struct savearea *ssp)
{
	if (measure_mode == MEASURE_TIMER)
		sample(0, ssp);
}

void
measure_slept(int kind, const void *lock, const void *caller, uint64_t since)
{
	boolean_t before;

	if (measure_mode == 0)
		return;
	before = ml_set_interrupts_enabled(FALSE);
	note(kind, 0, (uintptr_t)caller, (uintptr_t)lock, host_time() - since);
	(void)ml_set_interrupts_enabled(before);
}

uint64_t
measure_next(uint64_t number, struct measured *to)
{
	uint64_t all = (uint64_t)table_cpus * ROOM;

	if (tables == NULL)
		return 0;
	for (; number < all; number++) {
		struct measured *m = &tables[number / ROOM].entry[number % ROOM];

		if (m->count) {
			*to = *m;
			return number + 1;
		}
	}
	return 0;
}

uint64_t
measure_lost(void)
{
	uint64_t lost = 0;
	unsigned int cpu;

	for (cpu = 0; tables && cpu < table_cpus; cpu++)
		lost += tables[cpu].lost;
	return lost;
}

int
measure_bind(int cpu)
{
	processor_t processor = PROCESSOR_NULL;

	if (cpu >= 0) {
		if ((unsigned int)cpu >= host_cpus() || !host_cpu_runs(cpu))
			return 0;
		processor = cpu_to_processor(cpu);
	}
	(void)thread_bind(processor);
	(void)thread_block(THREAD_CONTINUE_NULL);
	return 1;
}
