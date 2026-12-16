/*
 * P13 payload: the C side of the 32-bit part. Built with the cross GCC with -m32,
 * big-endian, and entered from entry32.S in 32-bit mode with MSR[HV] set. Writes one line from 32-bit
 * mode to the OPAL console through opal32.S, then asks OPAL to power down from 32-bit mode.
 */
#include <stddef.h>
#include <stdint.h>
#include "payload.h"

/* Set by entry32.S, read by opal32.S: the values skiboot handed over, kept whole */
uint64_t p32_fdt;
uint64_t p32_opal_base;
uint64_t p32_opal_entry;

int32_t p32_opal_call(uint32_t token, uint32_t a0, uint32_t a1, uint32_t a2);
void p32_main(void);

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
	int64_t len;	/* OPAL_CONSOLE_WRITE takes an int64_t * */
};

static void line_str(struct line *l, const char *s)
{
	while (*s && l->len < (int64_t)sizeof(l->buf))
		l->buf[l->len++] = *s++;
}

static void line_hex32(struct line *l, uint32_t v)
{
	static const char digits[] = "0123456789abcdef";
	int shift;

	for (shift = 28; shift >= 0; shift -= 4)
		if (l->len < (int64_t)sizeof(l->buf))
			l->buf[l->len++] = digits[(v >> shift) & 0xf];
}

/* A 64-bit value as 16 hex digits, the same format as main.c's line_hex */
static void line_hex64(struct line *l, uint32_t hi, uint32_t lo)
{
	line_str(l, "0x");
	line_hex32(l, hi);
	line_hex32(l, lo);
}

/*
 * OPAL_CONSOLE_WRITE on terminal 0 (doc/opal-api/opal-console-read-write-1-2.rst lines 29-49), as
 * main.c's console_write: partial writes go on with the rest, OPAL_BUSY and OPAL_BUSY_EVENT are
 * retried a bounded number of times.
 */
static int32_t console_write(const char *buf, int64_t len)
{
	int tries = 0;

	while (len > 0) {
		int64_t n = len;
		int32_t rc = p32_opal_call(OPAL_CONSOLE_WRITE, 0, (uint32_t)&n, (uint32_t)buf);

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

/* The whole 64-bit MSR: mfmsr gives all 64 bits in 32-bit mode too; srdi takes the high word. */
static void read_msr(uint32_t *hi, uint32_t *lo)
{
	uint32_t h, l;

	__asm__ volatile("mfmsr %1\n\tsrdi %0, %1, 32" : "=r"(h), "=&r"(l));
	*hi = h;
	*lo = l;
}

void p32_main(void)
{
	struct line l;
	uint32_t msr_hi, msr_lo;

	read_msr(&msr_hi, &msr_lo);

	l.len = 0;
	line_str(&l, "p13-payload: ");
	line_str(&l, (msr_hi & (uint32_t)(MSR_SF >> 32)) ? "64-bit" : "32-bit");
	line_str(&l, " mode, MSR ");
	line_hex64(&l, msr_hi, msr_lo);
	line_str(&l, ", OPAL base ");
	line_hex64(&l, (uint32_t)(p32_opal_base >> 32), (uint32_t)p32_opal_base);
	line_str(&l, ", entry ");
	line_hex64(&l, (uint32_t)(p32_opal_entry >> 32), (uint32_t)p32_opal_entry);
	line_str(&l, ", fdt ");
	line_hex64(&l, (uint32_t)(p32_fdt >> 32), (uint32_t)p32_fdt);
	line_end(&l);

	l.len = 0;
	line_str(&l, "p13-payload: powering down from 32-bit mode");
	line_end(&l);
	for (;;)
		p32_opal_call(OPAL_CEC_POWER_DOWN, 0, 0, 0);
}
