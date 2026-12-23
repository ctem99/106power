/*
 * Runs little-endian from the first C line on: asks OPAL for little-endian interrupts, puts the vectors in place, traps
 * once and says on OPAL's console what it found. The line "p29: end" and a power-down follow only if the handler came
 * back.
 */
#include "payload.h"

static struct frame frame;
static volatile uint64_t traps;

static inline uint64_t
mfmsr(void)
{
	uint64_t v;
	__asm__ volatile ("mfmsr %0" : "=r"(v));
	return v;
}

#define mfspr(n) ({ uint64_t v_; __asm__ volatile ("mfspr %0, %1" : "=r"(v_) : "i"(n)); v_; })
#define mtspr(n, v) __asm__ volatile ("mtspr %0, %1" : : "i"(n), "r"((uint64_t)(v)))

static void
print(const char *s)
{
	uint64_t n = 0;

	while (s[n]) {
		n++;
	}
	while (n) {
		/* what OPAL reads and writes in memory is big-endian */
		volatile uint64_t length = __builtin_bswap64(n);
		uint64_t done;

		if (opal_call(OPAL_CONSOLE_WRITE, 0, (uint64_t)&length, (uint64_t)s)) {
			return;
		}
		done = __builtin_bswap64(length);
		s += done;
		n -= done;
	}
}

static void
print_value(const char *name, uint64_t v)
{
	char text[20] = " 0x";

	for (int i = 0; i < 16; i++) {
		text[3 + i] = "0123456789abcdef"[v >> (60 - 4 * i) & 15];
	}
	text[19] = 0;
	print(name);
	print(text);
}

void
exception(struct frame *f)
{
	print_value("p29: interrupt", f->vector);
	print_value(", handler's MSR", f->msr);
	print_value(", SRR0", f->srr0);
	print_value(", SRR1", f->srr1);
	print("\n");
	if (f->vector != 0x700 || ++traps != 1) {
		for (;;) {
		}
	}
	f->srr0 += 4;
}

static void
place_vectors(void)
{
	extern char exception_stack_top[];
	uint64_t toc;

	__asm__ volatile ("mr %0, 2" : "=r"(toc));
	frame.common = (uint64_t)exception_common;
	frame.stack = (uint64_t)exception_stack_top - 64;
	frame.toc = toc;
	mtspr(SPR_HSPRG0, &frame);

	for (uint64_t at = 0; at < (uint64_t)(vectors_end - vectors_start); at += 8) {
		*(volatile uint64_t *)(VECTOR_FIRST + at) = *(const uint64_t *)(vectors_start + at);
	}
	for (uint64_t at = VECTOR_FIRST; at < VECTOR_END; at += 128) {
		__asm__ volatile ("dcbst 0, %0; sync; icbi 0, %0" : : "r"(at) : "memory");
	}
	__asm__ volatile ("sync; isync" : : : "memory");
}

void
payload_main(void)
{
	print_value("p29: little-endian, MSR", mfmsr());
	print_value(", HID0", mfspr(SPR_HID0));
	print("\n");
#if LITTLE_ENDIAN_INTERRUPTS
	print_value("p29: OPAL_REINIT_CPUS returned", (uint64_t)opal_call(OPAL_REINIT_CPUS, OPAL_REINIT_CPUS_HILE_LE, 0, 0));
	print_value(", HID0", mfspr(SPR_HID0));
	print("\n");
#endif
	place_vectors();
	take_trap();
	print(traps == 1 ? "p29: end\n" : "p29: no trap was taken\n");
	opal_call(OPAL_CEC_POWER_DOWN, 0, 0, 0);
	for (;;) {
	}
}
