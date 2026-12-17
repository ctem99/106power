/*
 * sl-powernv8 loader: the 32-bit part, reached when the kernel returns to its booter. xnu's start.s
 * does that for a processor its processor_types table does not know: the last entry (mask 0, "All
 * other processors are not supported") names initUnsupported, which is "mtlr r2; blr" with r2 the LR
 * saved at _start (xnu-1456.1.26 osfmk/ppc/start.s lines 127, 892-894, 1265-1282). entry32.S saved
 * the registers; this reports them through OPAL from 32-bit mode (opal32.S, as in the P13 payload)
 * and powers down.
 */
#include <stddef.h>
#include <stdint.h>
#include "payload.h"

/* entry32.S: r3, r4, r2, r1, MSR, PVR as the kernel left them */
uint64_t p32_regs[6];

int32_t p32_opal_call(uint32_t token, uint32_t a0, uint32_t a1, uint32_t a2);
void p32_main(void);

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

struct line {
	char buf[200];
	int64_t len;	/* OPAL_CONSOLE_WRITE takes an int64_t * */
};

static void line_str(struct line *l, const char *s)
{
	while (*s && l->len < (int64_t)sizeof(l->buf))
		l->buf[l->len++] = *s++;
}

static void line_hex64(struct line *l, uint64_t v)
{
	static const char digits[] = "0123456789abcdef";
	int shift;

	line_str(l, "0x");
	for (shift = 60; shift >= 0; shift -= 4)
		if (l->len < (int64_t)sizeof(l->buf))
			l->buf[l->len++] = digits[(uint32_t)(v >> shift) & 0xf];
}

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
	l->len = 0;
}

void p32_main(void)
{
	struct line l = { .len = 0 };

	line_str(&l, "sl-powernv8: the kernel returned to the loader: r3 ");
	line_hex64(&l, p32_regs[0]);
	line_str(&l, ", r4 ");
	line_hex64(&l, p32_regs[1]);
	line_str(&l, ", r2 ");
	line_hex64(&l, p32_regs[2]);
	line_end(&l);
	line_str(&l, "sl-powernv8: MSR ");
	line_hex64(&l, p32_regs[4]);
	line_str(&l, ", PVR ");
	line_hex64(&l, p32_regs[5]);
	line_str(&l, ", r1 ");
	line_hex64(&l, p32_regs[3]);
	line_end(&l);
	line_str(&l, "sl-powernv8: powering down from 32-bit mode");
	line_end(&l);
	for (;;)
		p32_opal_call(OPAL_CEC_POWER_DOWN, 0, 0, 0);
}
