/*
 * P13 payload: the C side. Writes one line to the OPAL console from 64-bit mode, installs the
 * exception vectors and checks them with one trap, then drops to 32-bit mode with MSR[HV] set through
 * hrfid (p13_enter32 in entry.S) into the 32-bit part (main32.c), which writes the second line and
 * powers down.
 *
 * Laid out after R/tools/ibmpower/ppc64le_hello (entry.S, exc-vecs.S, opal.S, main.c, console.c); built
 * big-endian, ELFv1, with the cross GCC 16.2.0 for powerpc64-linux-gnu.
 */
#include <stddef.h>
#include <stdint.h>
#include "payload.h"

/* Read by opal.S through the TOC */
uint64_t p13_opal_base;
uint64_t p13_opal_entry;

/* exc-vecs.S, opal.S, entry.S, p32.S */
extern char p13_exc_base[], p13_exc_end[];
extern char p13_p32_image[];
void p13_enter32(uint64_t entry, void *fdt, uint64_t opal_base, uint64_t opal_entry);
extern const uint32_t p13_test_trap_insn[];
void p13_test_trap(void);
long opal_console_write(long term, int64_t *length, const char *buffer);
long opal_cec_power_down(long request);

void c_main(void *fdt, uint64_t opal_base, uint64_t opal_entry);

struct exc_frame {
	uint64_t gpr[32];
	uint64_t lr, ctr, cr, xer;
	uint64_t srr0, srr1, hsrr0, hsrr1;
	uint64_t vec, hv, handler;
	uint64_t pad;
};

_Static_assert(offsetof(struct exc_frame, gpr[31]) == EF_GPR(31), "EF_GPR");
_Static_assert(offsetof(struct exc_frame, lr) == EF_LR, "EF_LR");
_Static_assert(offsetof(struct exc_frame, ctr) == EF_CTR, "EF_CTR");
_Static_assert(offsetof(struct exc_frame, cr) == EF_CR, "EF_CR");
_Static_assert(offsetof(struct exc_frame, xer) == EF_XER, "EF_XER");
_Static_assert(offsetof(struct exc_frame, srr0) == EF_SRR0, "EF_SRR0");
_Static_assert(offsetof(struct exc_frame, srr1) == EF_SRR1, "EF_SRR1");
_Static_assert(offsetof(struct exc_frame, hsrr0) == EF_HSRR0, "EF_HSRR0");
_Static_assert(offsetof(struct exc_frame, hsrr1) == EF_HSRR1, "EF_HSRR1");
_Static_assert(offsetof(struct exc_frame, vec) == EF_VEC, "EF_VEC");
_Static_assert(offsetof(struct exc_frame, hv) == EF_HV, "EF_HV");
_Static_assert(offsetof(struct exc_frame, handler) == EF_HANDLER, "EF_HANDLER");
_Static_assert(sizeof(struct exc_frame) == EF_SIZE, "EF_SIZE");

/* The exception stack with the frame on top; HSPRG0 points at the frame. */
static struct {
	uint8_t stack[16384];
	struct exc_frame frame;
} exc_area __attribute__((aligned(16)));

static volatile int trap_seen;

/* Called by the compiler for block copies and clears; the build turns off loop-to-call rewriting. */
void *memcpy(void *dst, const void *src, size_t n)
{
	uint8_t *d = dst;
	const uint8_t *s = src;

	while (n--)
		*d++ = *s++;
	return dst;
}

void *memset(void *dst, int c, size_t n)
{
	uint8_t *d = dst;

	while (n--)
		*d++ = (uint8_t)c;
	return dst;
}

/* --- console --- */

struct line {
	char buf[160];
	int64_t len;
};

static void line_str(struct line *l, const char *s)
{
	while (*s && l->len < (int64_t)sizeof(l->buf))
		l->buf[l->len++] = *s++;
}

static void line_hex(struct line *l, uint64_t v)
{
	static const char digits[] = "0123456789abcdef";
	int shift;

	line_str(l, "0x");
	for (shift = 60; shift >= 0; shift -= 4)
		if (l->len < (int64_t)sizeof(l->buf))
			l->buf[l->len++] = digits[(v >> shift) & 0xf];
}

/*
 * OPAL_CONSOLE_WRITE on terminal 0 (doc/opal-api/opal-console-read-write-1-2.rst lines 29-49): the
 * length goes by pointer and comes back as the count written; partial writes are valid, so the
 * rest is written again; OPAL_BUSY and OPAL_BUSY_EVENT are retried a bounded number of times.
 */
static long console_write(const char *buf, int64_t len)
{
	int tries = 0;

	while (len > 0) {
		int64_t n = len;
		long rc = opal_console_write(0, &n, buf);

		if (rc == OPAL_BUSY || rc == OPAL_BUSY_EVENT) {
			if (++tries > 1000)
				return rc;
			continue;
		}
		if (rc != OPAL_SUCCESS)
			return rc;
		if (n < 0 || n > len)
			return OPAL_SUCCESS;
		buf += n;
		len -= n;
		if (n == 0 && ++tries > 1000)
			return OPAL_BUSY;
	}
	return OPAL_SUCCESS;
}

static void line_end(struct line *l)
{
	if (l->len >= (int64_t)sizeof(l->buf))
		l->len = sizeof(l->buf) - 1;
	l->buf[l->len++] = '\n';
	console_write(l->buf, l->len);
}

/* --- machine state --- */

static uint64_t mfmsr(void)
{
	uint64_t v;

	__asm__ volatile("mfmsr %0" : "=r"(v));
	return v;
}

static void power_down(void)
{
	for (;;)
		opal_cec_power_down(0);
}

/* --- exceptions --- */

static int vector_is_hv(uint64_t vec)
{
	/* the vectors ppc64le_hello's exc-vecs.S sends to exc_hv (HSRR0/HSRR1) */
	return vec == 0x980 || vec == 0xE00 || vec == 0xE20 || vec == 0xE40 ||
	       vec == 0xE60 || vec == 0xE80 || vec == 0xF80;
}

void exc_handler(struct exc_frame *f);

void exc_handler(struct exc_frame *f)
{
	struct line l = { .len = 0 };

	f->hv = vector_is_hv(f->vec);
	if (f->vec == 0x700 && f->srr0 == (uint64_t)p13_test_trap_insn && !trap_seen) {
		trap_seen = 1;
		line_str(&l, "p13-payload: trap at ");
		line_hex(&l, f->srr0);
		line_str(&l, " taken at vector ");
		line_hex(&l, f->vec);
		line_str(&l, ", SRR1 ");
		line_hex(&l, f->srr1);
		line_end(&l);
		f->srr0 += 4;
		return;
	}
	line_str(&l, "p13-payload: unexpected exception at vector ");
	line_hex(&l, f->vec);
	line_str(&l, ", SRR0 ");
	line_hex(&l, f->hv ? f->hsrr0 : f->srr0);
	line_str(&l, ", SRR1 ");
	line_hex(&l, f->hv ? f->hsrr1 : f->srr1);
	line_end(&l);
	power_down();
}

/*
 * The block of exc-vecs.S from EXC_COPY_START up goes to the same real addresses; then the data
 * cache is written back and the instruction cache invalidated over it, in 32-byte steps.
 */
static void exc_install(void)
{
	uint8_t *dst = (uint8_t *)EXC_COPY_START;
	const uint8_t *src = (const uint8_t *)p13_exc_base + EXC_COPY_START;
	uint64_t len = (uint64_t)(p13_exc_end - p13_exc_base) - EXC_COPY_START;
	uint64_t a;

	exc_area.frame.handler = (uint64_t)exc_handler;
	__asm__ volatile("mtspr %0, %1" : : "i"(SPRN_HSPRG0), "r"(&exc_area.frame) : "memory");

	memcpy(dst, src, len);
	for (a = EXC_COPY_START; a < EXC_COPY_START + len; a += 32)
		__asm__ volatile("dcbst 0, %0" : : "r"(a) : "memory");
	__asm__ volatile("sync" : : : "memory");
	for (a = EXC_COPY_START; a < EXC_COPY_START + len; a += 32)
		__asm__ volatile("icbi 0, %0" : : "r"(a) : "memory");
	__asm__ volatile("sync; isync" : : : "memory");
}

void c_main(void *fdt, uint64_t opal_base, uint64_t opal_entry)
{
	struct line l = { .len = 0 };
	uint64_t msr = mfmsr();

	p13_opal_base = opal_base;
	p13_opal_entry = opal_entry;

	line_str(&l, "p13-payload: ");
	line_str(&l, (msr >> 63) ? "64-bit" : "32-bit");
	line_str(&l, " mode, MSR ");
	line_hex(&l, msr);
	line_str(&l, ", OPAL base ");
	line_hex(&l, opal_base);
	line_str(&l, ", entry ");
	line_hex(&l, opal_entry);
	line_str(&l, ", fdt ");
	line_hex(&l, (uint64_t)fdt);
	line_end(&l);

	exc_install();
	p13_test_trap();

	l.len = 0;
	if (!trap_seen) {
		line_str(&l, "p13-payload: the trap did not reach the handler, powering down");
		line_end(&l);
		power_down();
	}
	line_str(&l, "p13-payload: back from the trap, dropping to 32-bit mode at ");
	line_hex(&l, (uint64_t)p13_p32_image);
	line_end(&l);
	p13_enter32((uint64_t)p13_p32_image, fdt, opal_base, opal_entry);
	power_down();
}
