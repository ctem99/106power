/*
 * PowerNVLook: what each processor's registers hold, for the first starts on a machine. A program cannot read them (HID0 is SPR 1008,
 * hypervisor privileged: POWER8 User's Manual 1.3 table 3-8). The kernel keeps what HID0 held when a processor entered it
 * (src/p20-xnu/patches/0602, pfHID0 of the per_proc) and is to leave it as it is, so both values are read and compared.
 *
 *   sysctl -n debug.look
 *
 * gives a line for each set of values found, with the number of processors that have it, and a last line with the outcome. More threads
 * than there are processors run at once until each processor has had one, or for 20 s; they end by themselves, since they come before
 * every program. Nothing is written to a register.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
extern "C" {
#include <sys/types.h>
#include <sys/sysctl.h>
#include <mach/thread_act.h>
#include <kern/thread.h>
boolean_t ml_set_interrupts_enabled(boolean_t enable);
unsigned int ml_phys_read(vm_offset_t real);
extern kern_return_t kernel_thread_start(thread_continue_t continuation, void *parameter, thread_t *thread);
}

#ifndef PF_HID0
#error "PF_HID0 is the offset of pfHID0 in the per_proc, from the kernel's assym.s"
#endif

#define PIRS	0x2000		/* POWER8: chip in bits above 7, core and thread below (User's Manual 3.7.6) */
#define SECONDS	20

struct values {
	UInt64	entered, hid0, lpcr, hfscr;
	UInt32	pvr;
	UInt32	seen;
};

static struct {
	struct values	of[PIRS];
	volatile SInt32	found, left;
	SInt32			wanted;
	UInt64			end;
} *look;

#define SPR(number) ({ UInt64 v; __asm__ volatile("mfspr %0," #number : "=r" (v)); v; })

static void read(void)
{
	boolean_t on = ml_set_interrupts_enabled(FALSE);
	UInt32 pir = (UInt32)SPR(1023);
	struct values *v = &look->of[pir % PIRS];
	unsigned long real;

	if (!v->seen) {
		__asm__ volatile("mfsprg %0,0" : "=r" (real));		/* the per_proc by its real address */
		v->entered = (UInt64)ml_phys_read(real + PF_HID0) << 32 | ml_phys_read(real + PF_HID0 + 4);
		v->hid0 = SPR(1008);
		v->lpcr = SPR(318);
		v->hfscr = SPR(190);
		v->pvr = (UInt32)SPR(287);
		v->seen = 1;
		OSIncrementAtomic(&look->found);
	}
	ml_set_interrupts_enabled(on);
}

static void run(void *, wait_result_t)
{
	while (look->found < look->wanted && mach_absolute_time() < look->end) {
		read();
		for (volatile int i = 0; i < 20000; i++)
			;
		thread_block(THREAD_CONTINUE_NULL);
	}
	OSDecrementAtomic(&look->left);
	thread_terminate(current_thread());
}

static bool same(const struct values *a, const struct values *b)
{
	return a->entered == b->entered && a->hid0 == b->hid0 && a->lpcr == b->lpcr && a->hfscr == b->hfscr && a->pvr == b->pvr;
}

static int say(struct sysctl_req *req, const char *text)
{
	return SYSCTL_OUT(req, text, strlen(text));
}

static int handler SYSCTL_HANDLER_ARGS
{
	char line[200];
	UInt32 ncpu = 0, i, k, count, changed = 0, sets = 0;
	OSIterator *processors;
	thread_t thread;
	int error = 0;

	if (!req->oldptr)
		return SYSCTL_OUT(req, NULL, 8192);
	/* hw.ncpu cannot be asked for here: the lock of the sysctls is held */
	processors = IOService::getMatchingServices(IOService::serviceMatching("IOCPU"));
	while (processors && processors->getNextObject())
		ncpu++;
	if (processors)
		processors->release();
	if (!ncpu)
		return EIO;
	look = (typeof(look))IOMalloc(sizeof(*look));
	if (!look)
		return ENOMEM;
	bzero(look, sizeof(*look));
	look->wanted = (SInt32)ncpu;
	clock_interval_to_deadline(SECONDS, kSecondScale, &look->end);
	for (i = 0; i < 2 * ncpu; i++) {
		OSIncrementAtomic(&look->left);
		if (kernel_thread_start(run, NULL, &thread) == KERN_SUCCESS)
			thread_deallocate(thread);
		else
			OSDecrementAtomic(&look->left);
	}
	while (look->left)
		IOSleep(10);

	for (i = 0; i < PIRS && !error; i++) {
		struct values *v = &look->of[i];
		if (!v->seen)
			continue;
		changed += v->entered != v->hid0;
		if (v->seen == 2)
			continue;
		for (count = 0, k = i; k < PIRS; k++)
			if (look->of[k].seen && same(v, &look->of[k])) {
				look->of[k].seen = 2;
				count++;
			}
		sets++;
		snprintf(line, sizeof(line), "look: %u processors as PIR 0x%x: HID0 0x%016llx at entry, 0x%016llx now, LPCR 0x%016llx, "
				 "HFSCR 0x%llx, PVR 0x%08x\n", (unsigned)count, (unsigned)i, v->entered, v->hid0, v->lpcr, v->hfscr, (unsigned)v->pvr);
		error = say(req, line);
	}
	if (!error) {
		snprintf(line, sizeof(line), "look: %u of %u processors read, %u sets of values, HID0 changed on %u", (unsigned)look->found,
				 (unsigned)ncpu, (unsigned)sets, (unsigned)changed);
		error = say(req, line);
	}
	IOFree(look, sizeof(*look));
	if (!error)
		error = SYSCTL_OUT(req, "", 1);
	return error;
}

SYSCTL_PROC(_debug, OID_AUTO, look, CTLTYPE_STRING | CTLFLAG_RD, 0, 0, handler, "A", "registers of each processor");

class org_106power_PowerNVLook : public IOService
{
	OSDeclareDefaultStructors(org_106power_PowerNVLook)

public:
	virtual bool start(IOService *provider);
};

#define super IOService
OSDefineMetaClassAndStructors(org_106power_PowerNVLook, IOService)

bool org_106power_PowerNVLook::start(IOService *provider)
{
	if (!super::start(provider))
		return false;
	sysctl_register_oid(&sysctl__debug_look);
	registerService();
	return true;
}
