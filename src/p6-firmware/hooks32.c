/*
 * P6 firmware layer: the C side of the 32-bit part. Made from src/p13-payload/main32.c. Built with the
 * cross GCC with -m32, big-endian, and entered from entry32.S in 32-bit mode with MSR[HV] set. Puts
 * OpenBIOS's console hooks into its entry table (payload.h), writes its line through OPAL and enters
 * OpenBIOS at its ELF entry with nothing in the registers (build/openbios-mini/patches/powernv/0001,
 * powernv.h: "No register carries anything in").
 *
 * The hooks serve OpenBIOS's console (its arch/ppc/powernv/console.c) with OPAL_CONSOLE_WRITE and
 * OPAL_CONSOLE_READ on terminal 0 through opal32.S, which switches to 64-bit mode around each OPAL call.
 * OpenBIOS calls them through powernv_call_hook (its start.S) in real mode (MSR[IR,DR] clear), 32-bit
 * mode, MSR[HV] set, on its own stack, which it maps 1:1, so the addresses it passes are real addresses.
 * Both calls take the length by pointer, a big-endian int64, and give back the bytes moved: skiboot's
 * console on qemu powernv8 is the LPC UART, whose read takes what its buffer and the UART hold and
 * returns OPAL_SUCCESS with 0 bytes when there is nothing (R/tools/ibmpower/skiboot/hw/lpc-uart.c lines
 * 386-435), and whose write copies what fits into its buffer, flushes it, and returns OPAL_TIMEOUT only
 * when nothing could be written for a while (lines 304-332).
 */
#include <stddef.h>
#include <stdint.h>
#include "payload.h"

/* Set by entry32.S, read by opal32.S: the values skiboot handed over, kept whole */
uint64_t p32_fdt;
uint64_t p32_opal_base;
uint64_t p32_opal_entry;

int32_t p32_opal_call(uint32_t token, uint32_t a0, uint32_t a1, uint32_t a2);
void p32_main(uint32_t ofw_entry, uint32_t table);
int p32_console_write(const char *buf, int len);
int p32_console_read(char *buf, int len);
int32_t p32_opal_call64(const uint64_t *args, uint32_t token);	/* opal32.S */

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

/* --- OpenBIOS's console hooks --- */

/*
 * One OPAL call of 'token' on terminal 0 for len bytes at buf: the bytes moved, 0 when OPAL is busy
 * (OPAL_BUSY, OPAL_BUSY_EVENT) or a service processor's console has no room (OPAL_HARDWARE): OpenBIOS
 * tries again. OPAL's negative return code on an error. OPAL is polled each time: a service processor's
 * console sends its text only then (main.c console_write).
 */
static int console_call(uint32_t token, const char *buf, int len)
{
	int64_t n = len;
	uint64_t events;
	int32_t rc;

	if (len <= 0)
		return 0;
	rc = p32_opal_call(token, 0, (uint32_t)&n, (uint32_t)buf);
	p32_opal_call(OPAL_POLL_EVENTS, (uint32_t)&events, 0, 0);
	if (rc == OPAL_BUSY || rc == OPAL_BUSY_EVENT || rc == OPAL_HARDWARE)
		return 0;
	if (rc != OPAL_SUCCESS)
		return rc < 0 ? rc : -1;
	if (n < 0 || n > len)
		return -1;
	return (int)n;
}

int p32_console_write(const char *buf, int len)
{
	return console_call(OPAL_CONSOLE_WRITE, buf, len);
}

int p32_console_read(char *buf, int len)
{
	return console_call(OPAL_CONSOLE_READ, buf, len);
}

/* --- the payload's own line --- */

struct line {
	char buf[160];
	int len;
};

static void line_str(struct line *l, const char *s)
{
	while (*s && l->len < (int)sizeof(l->buf))
		l->buf[l->len++] = *s++;
}

static void line_hex32(struct line *l, uint32_t v)
{
	static const char digits[] = "0123456789abcdef";
	int shift;

	for (shift = 28; shift >= 0; shift -= 4)
		if (l->len < (int)sizeof(l->buf))
			l->buf[l->len++] = digits[(v >> shift) & 0xf];
}

/* A 64-bit value as 16 hex digits, the same format as main.c's line_hex */
static void line_hex64(struct line *l, uint32_t hi, uint32_t lo)
{
	line_str(l, "0x");
	line_hex32(l, hi);
	line_hex32(l, lo);
}

/* The whole line through the write hook, as OpenBIOS will write: partial writes go on with the rest. */
static void line_end(struct line *l)
{
	const char *p = l->buf;
	int left, tries = 0;

	if (l->len >= (int)sizeof(l->buf))
		l->len = sizeof(l->buf) - 1;
	l->buf[l->len++] = '\n';
	left = l->len;
	while (left > 0 && tries < 1000) {
		int n = p32_console_write(p, left);

		if (n < 0)
			break;
		if (n == 0) {
			tries++;
			continue;
		}
		p += n;
		left -= n;
	}
	l->len = 0;
}

/* The whole 64-bit MSR: mfmsr gives all 64 bits in 32-bit mode too; srdi takes the high word. */
static void read_msr(uint32_t *hi, uint32_t *lo)
{
	uint32_t h, l;

	__asm__ volatile("mfmsr %1\n\tsrdi %0, %1, 32" : "=r"(h), "=&r"(l));
	*hi = h;
	*lo = l;
}

void p32_main(uint32_t ofw_entry, uint32_t table)
{
	struct ofw_table *t = (struct ofw_table *)table;
	struct line l;
	uint32_t msr_hi, msr_lo;

	t->console_write = (uint32_t)p32_console_write;
	t->console_read = (uint32_t)p32_console_read;
	t->opal_call = (uint32_t)p32_opal_call64;

	read_msr(&msr_hi, &msr_lo);
	l.len = 0;
	line_str(&l, "p6-firmware: ");
	line_str(&l, (msr_hi & (uint32_t)(MSR_SF >> 32)) ? "64-bit" : "32-bit");
	line_str(&l, " mode, MSR ");
	line_hex64(&l, msr_hi, msr_lo);
	line_str(&l, ", hooks write ");
	line_hex64(&l, 0, t->console_write);
	line_str(&l, " read ");
	line_hex64(&l, 0, t->console_read);
	line_str(&l, ", entering OpenBIOS at ");
	line_hex64(&l, 0, ofw_entry);
	line_end(&l);

	((void (*)(void))ofw_entry)();

	l.len = 0;
	line_str(&l, "p6-firmware: OpenBIOS returned, powering down");
	line_end(&l);
	for (;;)
		p32_opal_call(OPAL_CEC_POWER_DOWN, 0, 0, 0);
}
