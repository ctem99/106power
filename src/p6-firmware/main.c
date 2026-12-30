/*
 * P6 firmware layer: the C side of the 64-bit part. Made from src/p13-payload/main.c (console,
 * exceptions, OPAL calls). Writes its line to the OPAL console, gives waiting threads back to OPAL, moves
 * the kernel file, the device tree and itself where they have to be ("the places" below), after which it
 * starts again; then installs the exception vectors for its own run, reads skiboot's flattened device tree,
 * shows the text that a kernel kept over a restart (kept.h), fills OpenBIOS's entry table (payload.h) with
 * the memory size, the initrd range, the FDT, the timebase rate and the reserved ranges, then drops to
 * 32-bit big-endian mode with MSR[HV] set through hrfid (p6_enter32 in entry.S) into the 32-bit part
 * (hooks32.c), which puts its console hooks into the table and enters OpenBIOS.
 *
 * The FDT (magic 0xd00dfeed; structure block tokens 1 BEGIN_NODE, 2 END_NODE, 3 PROP, 4 NOP, 9 END:
 * devicetree-specification, as src/sl-powernv8/main.c reads it) as skiboot builds it:
 *  - memory: the nodes under the root with device_type "memory", their "reg" (address, size) in the
 *    root's #address-cells and #size-cells (R/tools/ibmpower/skiboot/core/mem_region.c lines 1115,
 *    1129);
 *  - the initrd: /chosen "linux,initrd-start" and "linux,initrd-end", 64-bit (core/init.c lines
 *    490-493), present when an initramfs was loaded;
 *  - the reserved ranges: the root's "reserved-ranges", pairs of 64-bit base and size
 *    (core/mem_region.c lines 1563-1568);
 *  - the memory reservation block: skiboot's reserved-ranges again; a kexec adds the initrd and the tree
 *    itself (R/tools/ibmpower/kexec-tools kexec/arch/ppc64/fs2dt.c);
 *  - the timebase rate: "timebase-frequency" of the first cpu node under /cpus.
 */
#include <stddef.h>
#include <stdint.h>
#include "payload.h"
#include "skitree.h"
#include "kept.h"

/* Read by opal.S through the TOC */
uint64_t p6_opal_base;
uint64_t p6_opal_entry;

/* exc-vecs.S, opal.S, entry.S, p32.S, ofw.S, ld.script */
extern char _start[];
extern char p6_exc_base[], p6_exc_end[];
extern char p6_p32_image[], p6_p32_image_end[];
extern char p6_ofw_image[], p6_ofw_image_end[];
extern char p6_ofw_entry[];
extern char p6_image_end[], p6_load_end[];
extern char p6_move_code[], p6_move_code_end[];
void p6_enter32(uint64_t entry32, void *fdt, uint64_t opal_base, uint64_t opal_entry,
		uint64_t ofw_entry, uint64_t table);
long opal_console_write(long term, int64_t *length, const char *buffer);
long opal_cec_power_down(long request);
long opal_poll_events(uint64_t *events);
long opal_query_cpu_status(uint64_t server, uint8_t *status);
long opal_reinit_cpus(uint64_t flags);
long opal_start_cpu(uint64_t server, uint64_t address);
void p6_thread_state(uint64_t lpcr);
extern char p6_thread_code[];
extern uint64_t p6_thread_opal_base, p6_thread_opal_entry;
extern volatile uint32_t p6_thread_count;
void p6_move_self(void *code, uint64_t to, uint64_t from, uint64_t bytes, void *fdt,
		  uint64_t opal_base, uint64_t opal_entry);

void c_main(void *fdt, uint64_t opal_base, uint64_t opal_entry, uint64_t here);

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

static uint64_t mftb(void)
{
	uint64_t v;

	__asm__ volatile("mftb %0" : "=r"(v));
	return v;
}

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

static void line_dec(struct line *l, uint64_t v)
{
	char d[20];
	int n = 0;

	do {
		d[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	while (n-- && l->len < (int64_t)sizeof(l->buf))
		l->buf[l->len++] = d[n];
}

/*
 * OPAL_CONSOLE_WRITE on terminal 0 (doc/opal-api/opal-console-read-write-1-2.rst lines 29-49): the
 * length goes by pointer and comes back as the count written; partial writes are valid, so the
 * rest is written again; OPAL_BUSY, OPAL_BUSY_EVENT and OPAL_HARDWARE, a service processor's console
 * without room, are retried for 5 s. That console sends what follows the first text only when OPAL is
 * polled (skiboot hw/fsp/fsp-console.c fsp_write_vserial, out_poke), so each write is followed by a poll.
 */
static long console_write(const char *buf, int64_t len)
{
	uint64_t began = mftb(), events;
	int tries = 0;

	while (len > 0) {
		int64_t n = len;
		long rc = opal_console_write(0, &n, buf);

		opal_poll_events(&events);
		if (rc == OPAL_BUSY || rc == OPAL_BUSY_EVENT || rc == OPAL_HARDWARE) {
			if (mftb() - began > 5 * 512000000UL)	/* POWER8's timebase */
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

static void fail(const char *why)
{
	struct line l = { .len = 0 };

	line_str(&l, "p6-firmware: ");
	line_str(&l, why);
	line_str(&l, ", powering down");
	line_end(&l);
	power_down();
}

/*
 * Cleared memory for a list whose length comes from the tree: from the image's end up to OpenBIOS's bytes, in
 * the part of the load segment ld fills with zeros. A move of the image starts it again and gives it all back.
 */
static char *table_next = p6_image_end;

static void *table_room(size_t bytes)
{
	char *p = table_next;

	bytes = (bytes + 15) & ~15UL;
	if (bytes > (size_t)(p6_ofw_image - p))
		fail("no room for the lists of memory below OpenBIOS");
	table_next = p + bytes;
	memset(p, 0, bytes);
	return p;
}

/* dcbst, sync, icbi, isync over [a, a + len) in 32-byte steps (any block size of 32 bytes or more) */
static void cache_sync(uint64_t a, uint64_t len)
{
	uint64_t p, end = a + len;

	for (p = a & ~31UL; p < end; p += 32)
		__asm__ volatile("dcbst 0, %0" : : "r"(p) : "memory");
	__asm__ volatile("sync" : : : "memory");
	for (p = a & ~31UL; p < end; p += 32)
		__asm__ volatile("icbi 0, %0" : : "r"(p) : "memory");
	__asm__ volatile("sync; isync" : : : "memory");
}

/* --- exceptions --- */

static int vector_is_hv(uint64_t vec)
{
	/* the vectors ppc64le_hello's exc-vecs.S sends to exc_hv (HSRR0/HSRR1) */
	return vec == 0x980 || vec == 0xE00 || vec == 0xE20 || vec == 0xE40 ||
	       vec == 0xE60 || vec == 0xE80 || vec == 0xF80;
}

void exc_handler(struct exc_frame *f);

/* No exception is expected while the 64-bit part runs: each one is reported and ends the run. */
void exc_handler(struct exc_frame *f)
{
	struct line l = { .len = 0 };

	f->hv = vector_is_hv(f->vec);
	line_str(&l, "p6-firmware: unexpected exception at vector ");
	line_hex(&l, f->vec);
	line_str(&l, ", SRR0 ");
	line_hex(&l, f->hv ? f->hsrr0 : f->srr0);
	line_str(&l, ", SRR1 ");
	line_hex(&l, f->hv ? f->hsrr1 : f->srr1);
	line_end(&l);
	power_down();
}

/* The block of exc-vecs.S from EXC_COPY_START up goes to the same real addresses. */
static void exc_install(void)
{
	uint8_t *dst = (uint8_t *)EXC_COPY_START;
	const uint8_t *src = (const uint8_t *)p6_exc_base + EXC_COPY_START;
	uint64_t len = (uint64_t)(p6_exc_end - p6_exc_base) - EXC_COPY_START;

	exc_area.frame.handler = (uint64_t)exc_handler;
	__asm__ volatile("mtspr %0, %1" : : "i"(SPRN_HSPRG0), "r"(&exc_area.frame) : "memory");
	memcpy(dst, src, len);
	cache_sync(EXC_COPY_START, len);
}

/* --- where OPAL is --- */

/*
 * r8 and r9 hold OPAL's base and entry when skiboot or the kernel's own loader (kexec -s) starts the layer. The
 * kexec of a petitboot of 2017 loads by kexec -l alone and leaves in them what Linux had there (kexec-lite
 * 2d3dbf7 kexec_trampoline.S, "Kernel calling convention": r3, r4 and r5). The tree has both in /ibm,opal
 * (skiboot core/opal.c add_opal_node), and what it says holds.
 */
static void opal_by_tree(const void *fdt, uint64_t *base, uint64_t *entry)
{
	const struct fdt_hdr *h = fdt;
	const uint8_t *p = (const uint8_t *)fdt + h->off_dt_struct;
	const uint8_t *end = p + h->size_dt_struct;
	const char *strs = (const char *)fdt + h->off_dt_strings;
	uint64_t b = 0, e = 0;

	while (p < end) {
		uint32_t tok = be32(p), plen;

		p += 4;
		if (tok == 1) {
			p += (str_len((const char *)p) + 4) & ~3UL;
		} else if (tok == 3) {
			plen = be32(p);
			if (plen == 8 && str_eq(strs + be32(p + 4), "opal-base-address"))
				b = be64(p + 8);
			if (plen == 8 && str_eq(strs + be32(p + 4), "opal-entry-address"))
				e = be64(p + 8);
			p += 8 + ((plen + 3) & ~3U);
		} else if (tok != 2 && tok != 4) {
			break;
		}
	}
	if (b && e) {
		*base = b;
		*entry = e;
	}
}

/* --- the threads kexec may have left waiting --- */

/* the threads of a cpu node are its ibm,ppc-interrupt-server#s (skiboot core/cpu.c lines 1351-1361) */
static void each_thread(const void *fdt, void (*f)(uint32_t server))
{
	const struct fdt_hdr *h = fdt;
	const uint8_t *p = (const uint8_t *)fdt + h->off_dt_struct;
	const uint8_t *end = p + h->size_dt_struct;
	const char *strs = (const char *)fdt + h->off_dt_strings;

	while (p < end) {
		uint32_t tok = be32(p), plen, i;

		p += 4;
		if (tok == 1) {
			p += (str_len((const char *)p) + 4) & ~3UL;
		} else if (tok == 3) {
			plen = be32(p);
			if (str_eq(strs + be32(p + 4), "ibm,ppc-interrupt-server#s"))
				for (i = 0; i + 4 <= plen; i += 4)
					f(be32(p + 8 + i));
			p += 8 + ((plen + 3) & ~3U);
		} else if (tok != 2 && tok != 4) {
			break;
		}
	}
}

static uint32_t my_pir;

static void wait_thread(uint32_t server)
{
	uint64_t began = mftb();
	uint8_t status;

	if (server == my_pir)
		return;
	/* a thread that OPAL does not have at all is none that kexec left */
	while (opal_query_cpu_status(server, &status) == OPAL_SUCCESS && status == OPAL_THREAD_STARTED)
		if (mftb() - began > 10 * 512000000UL)		/* 10 s of POWER8's timebase */
			fail("a waiting thread did not go back to OPAL");
}

/*
 * When address 0 holds the copy kexec makes of this image's first bytes, threads may wait at 0x60 of it
 * (entry.S): they are told where OPAL is and sent back there, since the kernel is loaded over them. Done
 * when no thread but this one is outside OPAL; then the copy is cleared, so that the start after a move does
 * not take it for a second kexec.
 */
static void hold_release(const void *fdt, uint64_t opal_base, uint64_t opal_entry)
{
	volatile uint64_t *low = (volatile uint64_t *)HOLD_GO;	/* HOLD_GO, _OPAL_BASE, _OPAL_ENTRY, _COUNT */
	uint32_t *copy = (uint32_t *)HOLD_THREADS;
	const uint32_t *own = (const uint32_t *)(_start + HOLD_THREADS);
	struct line l = { .len = 0 };
	unsigned int i;

	__asm__("" : "+r"(copy));	/* an address the compiler does not take for a null pointer */
	__asm__("" : "+r"(low));
	for (i = 0; i < (HOLD_SIZE - HOLD_THREADS) / 4; i++)
		if (copy[i] != own[i])
			return;
	low[1] = opal_base;
	low[2] = opal_entry;
	__asm__ volatile("sync" : : : "memory");
	low[0] = 1;
	__asm__ volatile("sync" : : : "memory");
	__asm__ volatile("mfspr %0, 1023" : "=r"(my_pir));	/* PIR */
	each_thread(fdt, wait_thread);
	line_str(&l, "p6-firmware: entered as by kexec, ");
	line_dec(&l, *(volatile uint32_t *)&low[3]);
	line_str(&l, " waiting thread(s) given back to OPAL");
	line_end(&l);
	for (i = 0; i < (HOLD_SIZE - HOLD_THREADS) / 4; i++)
		*(volatile uint32_t *)&copy[i] = 0;
}

/* --- big-endian interrupts --- */

#define HID0_HILE_POWER8	(1UL << (63 - 19))	/* skiboot include/processor.h, SPR_HID0_POWER8_HILE */
#define HID0_HILE_POWER9	(1UL << (63 - 4))	/* the same, SPR_HID0_POWER9_HILE and POWER10_HILE */
#define PVR_POWER9		0x4e			/* the first version after those of POWER8, 0x4b to 0x4d */

static uint64_t mfhid0(void)
{
	uint64_t v;

	__asm__ volatile("mfspr %0, 1008" : "=r"(v));
	return v;
}

/*
 * A POWER8 takes its interrupts in hypervisor state with the byte order of HID0[HILE], bit 19. A
 * little-endian Linux has OPAL set it on every thread and leaves it so when it starts this layer by kexec;
 * the kernel's handlers are big-endian. OPAL clears it on all threads, for which all but this one have to be
 * in OPAL (doc/opal-api/opal-reinit-cpus-70.rst): so skiboot leaves them, and a Linux that ends, or
 * hold_release() above. OPAL itself waits a second for one still on its way. A refusal matters only when
 * the bit is set.
 *
 * A POWER9 has the bit elsewhere, and is asked in the same call for hash tables in place of radix trees:
 * OpenBIOS translates by one.
 */
static void big_endian_interrupts(void)
{
	struct line l = { .len = 0 };
	uint64_t before = mfhid0(), after, hile = HID0_HILE_POWER8, flags = OPAL_REINIT_CPUS_HILE_BE;
	uint32_t pvr;
	long rc;

	__asm__ volatile("mfpvr %0" : "=r"(pvr));
	if (pvr >> 16 >= PVR_POWER9) {
		hile = HID0_HILE_POWER9;
		flags |= OPAL_REINIT_CPUS_MMU_HASH;
	}
	rc = opal_reinit_cpus(flags);
	after = mfhid0();
	line_str(&l, "p6-firmware: big-endian interrupts asked of OPAL, answer ");
	line_hex(&l, (uint64_t)rc);
	line_str(&l, ", HID0 ");
	line_hex(&l, before);
	line_str(&l, " to ");
	line_hex(&l, after);
	line_end(&l);
	if (after & hile)
		fail("interrupts are still taken little-endian");
}

/* --- the settings of the threads --- */

static uint32_t nstarted;

static uint64_t mflpcr(void)
{
	uint64_t v;

	__asm__ volatile("mfspr %0, 318" : "=r"(v));	/* SPRN_LPCR */
	return v;
}

static void start_thread(uint32_t server)
{
	uint8_t status;

	if (server == my_pir)
		return;
	/* one that OPAL does not have runs no program */
	if (opal_query_cpu_status(server, &status) != OPAL_SUCCESS)
		return;
	if (opal_start_cpu(server, (uint64_t)p6_thread_code) != OPAL_SUCCESS)
		fail("OPAL does not start a thread to put its settings right");
	nstarted++;
}

/*
 * An operating system that starts the layer by kexec leaves its settings in every thread, also in those it
 * gave back to OPAL: skiboot sets them when it starts the machine, not when a thread returns
 * (core/cpu.c opal_return_cpu). The worst is LPCR[AIL], bits 39:40: Linux has 3 there, and an interrupt
 * that comes while address translation is on is then taken at 0xc000000000004000 and up, where the
 * kernel has nothing. So this thread and, by a start and a return, every other gets skiboot's.
 * Nothing is done when LPCR is as skiboot leaves it: then skiboot has started the layer.
 */
static void thread_settings(const void *fdt)
{
	struct line l = { .len = 0 };
	uint64_t before = mflpcr(), began;

	if ((before & ~LPCR_PECE) == LPCR_SKIBOOT)
		return;
	__asm__ volatile("mfspr %0, 1023" : "=r"(my_pir));	/* PIR */
	p6_thread_state(LPCR_SKIBOOT | LPCR_PECE_EE | LPCR_PECE_DEC);
	p6_thread_opal_base = p6_opal_base;
	p6_thread_opal_entry = p6_opal_entry;
	p6_thread_count = 0;
	__asm__ volatile("sync" : : : "memory");
	nstarted = 0;
	each_thread(fdt, start_thread);
	for (began = mftb(); p6_thread_count != nstarted;)
		if (mftb() - began > 10 * 512000000UL)		/* 10 s of POWER8's timebase */
			fail("a thread started to put its settings right did not come");
	each_thread(fdt, wait_thread);
	line_str(&l, "p6-firmware: an operating system's settings taken from this thread and ");
	line_dec(&l, nstarted);
	line_str(&l, " other(s), LPCR ");
	line_hex(&l, before);
	line_str(&l, " to ");
	line_hex(&l, mflpcr());
	line_end(&l);
}

/* --- the places --- */

/*
 * What must lie somewhere: this image at P6_LINK_BASE, with OpenBIOS's memory behind it up to OFW_MEM_END;
 * before it the range of kept.h, which nothing else may hold;
 * the kernel file and the tree where OpenBIOS reaches them and no kernel is loaded over them, from
 * PLACE_LOW up to 2 GiB (build/openbios-mini/patches/powernv/0013, powernv_boot_macosx; 0001, powernv.h).
 * skiboot leaves everything so. kexec does not: the image and the file at the lowest free RAM, the tree at
 * the highest (kexec-elf-ppc64.c). What lies wrong is moved, first the file, then the tree, each to RAM that
 * nothing holds, then the image, which by then has nothing but itself in its way.
 */
#define LAYER_BASE	0x20000000UL
#define OFW_MEM_END	0x20d00000UL	/* POWERNV_OF_END */
#define PLACE_LOW	0x1e300000UL	/* FB_BASE + FB_SIZE */
#define PLACE_HIGH	0x80000000UL	/* POWERNV_RAM_LIMIT */
#define PLACE_ALIGN	0x10000UL

struct span {
	uint64_t base, size;
};

static struct span *taken;
static unsigned int ntaken, taken_room;

static int overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
	return an && bn && a < b + bn && b < a + an;
}

static void take(uint64_t base, uint64_t size)
{
	if (ntaken == taken_room)
		fail("too many ranges to keep clear of");
	taken[ntaken].base = base;
	taken[ntaken++].size = size;
}

/* the lowest free place for size bytes behind the layer; the RAM that starts at 0 ends at ram */
static uint64_t find_place(uint64_t size, uint64_t ram, const char *what)
{
	uint64_t top = ram < PLACE_HIGH ? ram : PLACE_HIGH, at = OFW_MEM_END;
	struct line l = { .len = 0 };
	unsigned int i;

	for (i = 0; i < ntaken;) {
		if (overlap(at, size, taken[i].base, taken[i].size)) {
			at = (taken[i].base + taken[i].size + PLACE_ALIGN - 1) & ~(PLACE_ALIGN - 1);
			i = 0;
		} else {
			i++;
		}
	}
	if (at < top && size <= top - at)
		return at;
	line_str(&l, "no free RAM below 2 GiB for ");
	line_str(&l, what);
	l.buf[l.len] = 0;
	fail(l.buf);
	return 0;
}

static int well_placed(uint64_t base, uint64_t size, uint64_t ram)
{
	return base >= PLACE_LOW && base < PLACE_HIGH && size <= PLACE_HIGH - base && base + size <= ram &&
	       !overlap(base, size, KEPT_BASE, KEPT_SIZE) && !overlap(base, size, LAYER_BASE, OFW_MEM_END - LAYER_BASE);
}

/* from to, by doublewords where both and the size allow it, in the order that lets the two overlap */
static void move(uint64_t to, uint64_t from, uint64_t size)
{
	uint64_t i;

	if ((to | from) & 7) {
		if (to < from)
			for (i = 0; i < size; i++)
				((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
		else
			for (i = size; i--;)
				((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
		return;
	}
	if (to < from) {
		for (i = 0; i + 8 <= size; i += 8)
			*(uint64_t *)(to + i) = *(const uint64_t *)(from + i);
		for (; i < size; i++)
			((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
	} else {
		for (i = size; i & 7; i--)
			((uint8_t *)to)[i - 1] = ((const uint8_t *)from)[i - 1];
		for (; i; i -= 8)
			*(uint64_t *)(to + i - 8) = *(const uint64_t *)(from + i - 8);
	}
}

static void moved_line(const char *what, uint64_t from, uint64_t to, uint64_t size)
{
	struct line l = { .len = 0 };

	line_str(&l, "p6-firmware: ");
	line_str(&l, what);
	line_str(&l, " moved from ");
	line_hex(&l, from);
	line_str(&l, " to ");
	line_hex(&l, to);
	line_str(&l, ", ");
	line_dec(&l, size);
	line_str(&l, " bytes");
	line_end(&l);
}

static void put_cells(uint8_t *p, uint32_t ncells, uint64_t v)
{
	if (ncells == 2) {
		*(uint32_t *)p = (uint32_t)(v >> 32);
		p += 4;
	}
	*(uint32_t *)p = (uint32_t)v;
}

/* an entry for what lies at 'from' names its new place */
static void rsvmap_moved(void *fdt, uint64_t from, uint64_t to)
{
	uint64_t *e;

	for (e = rsvmap(fdt); e[1]; e += 2)
		if (e[0] == from)
			e[0] = to;
}

/*
 * Moves what lies wrong and starts again in the right place, with the device tree in r3 telling where the
 * kernel file is now; returns when everything lies right.
 */
static void put_in_place(void *fdt, struct fdt_info *in, uint64_t here, uint64_t opal_base, uint64_t opal_entry)
{
	uint64_t len = (uint64_t)(p6_load_end - _start), tree = (uint64_t)fdt;
	uint64_t tree_size = ((const struct fdt_hdr *)fdt)->totalsize;
	uint64_t file = in->initrd_start, file_size = 0, ram = ram_from_zero(in), to, code;
	uint64_t *e;
	uint32_t i;

	if (in->initrd_start_at && in->initrd_end_at && in->initrd_end > file)
		file_size = in->initrd_end - file;
	if (here == P6_LINK_BASE && well_placed(tree, tree_size, ram) &&
	    (!file_size || well_placed(file, file_size, ram)))
		return;

	/* the reserved ranges and the five below */
	taken_room = rsv_count(fdt, in) + 5;
	taken = table_room(taken_room * sizeof(*taken));

	/* kept clear of: the reserved ranges, and what is to be moved until it has been */
	for (i = 0; in->rsv && i + 16 <= in->rsv_len; i += 16)
		take(be64(in->rsv + i), be64(in->rsv + i + 8));
	for (e = rsvmap(fdt); e[1]; e += 2)
		if (e[0] != tree && !(file_size && e[0] == file))
			take(e[0], e[1]);
	for (i = 0; i < ntaken; i++)
		if (overlap(taken[i].base, taken[i].size, P6_LINK_BASE, OFW_MEM_END - P6_LINK_BASE))
			fail("a reserved range lies where the layer has to run");
	if (ram < OFW_MEM_END)
		fail("no RAM where the layer has to run");
	take(LAYER_BASE, OFW_MEM_END - LAYER_BASE);
	take(here, len);
	take(tree, tree_size);

	if (file_size && !well_placed(file, file_size, ram)) {
		to = find_place(file_size, ram, "the kernel file");
		moved_line("kernel file", file, to, file_size);
		move(to, file, file_size);
		put_cells(in->initrd_start_at, in->initrd_start_cells, to);
		put_cells(in->initrd_end_at, in->initrd_end_cells, to + file_size);
		rsvmap_moved(fdt, file, to);
		file = to;
	}
	if (file_size)
		take(file, file_size);

	if (!well_placed(tree, tree_size, ram)) {
		to = find_place(tree_size, ram, "the device tree");
		moved_line("device tree", tree, to, tree_size);
		rsvmap_moved(fdt, tree, to);
		move(to, tree, tree_size);
		take(to, tree_size);
		tree = to;
	}

	if (here == P6_LINK_BASE) {
		/* only the others lay wrong: they are read again where they are now */
		to = here;
	} else {
		moved_line("layer", here, P6_LINK_BASE, len);
		to = P6_LINK_BASE;
	}
	code = find_place((uint64_t)(p6_move_code_end - p6_move_code), ram, "the code of the last move");
	memcpy((void *)code, p6_move_code, (size_t)(p6_move_code_end - p6_move_code));
	cache_sync(code, (uint64_t)(p6_move_code_end - p6_move_code));
	p6_move_self((void *)code, to, here, len, (void *)tree, opal_base, opal_entry);
}

/* --- the text kept over a restart (kept.h) --- */

#define KEPT_TAIL	8192UL		/* what is shown of the messages before a panic */

/* Text of any length to the console, which is given 5 s to take the next part of it */
static void kept_write(const char *text, uint64_t len)
{
	uint64_t began = mftb(), done = 0, events;
	char part[128];

	while (done < len) {
		int64_t n = 0;
		long rc;

		for (; n < (int64_t)sizeof(part) && done + n < len; n++) {
			char c = text[done + n];

			part[n] = c == '\n' || c == '\t' || (c >= ' ' && c < 127) ? c : '.';
		}
		rc = opal_console_write(0, &n, part);
		if (rc == OPAL_SUCCESS && n > 0) {
			done += n;
			began = mftb();
		} else if ((rc != OPAL_SUCCESS && rc != OPAL_BUSY && rc != OPAL_BUSY_EVENT && rc != OPAL_HARDWARE) ||
			   mftb() - began > 5 * 512000000UL) {	/* POWER8's timebase */
			return;
		}
		opal_poll_events(&events);
	}
}

static uint64_t kept_sum(const char *text, uint64_t len, uint64_t sum)
{
	uint64_t i;

	for (i = 0; i < len; i++)
		sum += (uint8_t)text[i] * (2 * i + 1);
	return sum;
}

static int kept_holds(const struct kept_header *k)
{
	uint32_t state = k->state & KEPT_STATE;

	return k->version == KEPT_VERSION && state >= KEPT_RUNS && state <= KEPT_ENDED &&
	       k->room == KEPT_RING_ROOM && k->panic_length <= KEPT_PANIC_ROOM &&
	       k->sum == kept_sum((const char *)k + KEPT_RING_AT, KEPT_RING_ROOM, k->count) &&
	       k->panic_sum == kept_sum((const char *)k + KEPT_PANIC_AT, k->panic_length, k->panic_length);
}

/* the end of the messages, from the start of a line */
static void kept_messages(const struct kept_header *k)
{
	const char *ring = (const char *)k + KEPT_RING_AT;
	uint64_t at = k->count > KEPT_TAIL ? k->count - KEPT_TAIL : 0, first;

	if (at)
		while (at < k->count && ring[at++ % KEPT_RING_ROOM] != '\n')
			;
	while (at < k->count) {
		first = at % KEPT_RING_ROOM;
		uint64_t n = k->count - at < KEPT_RING_ROOM - first ? k->count - at : KEPT_RING_ROOM - first;

		kept_write(ring + first, n);
		at += n;
	}
}

static void kept_line(const char *a, uint64_t seconds, const char *b)
{
	struct line l = { .len = 0 };

	line_str(&l, "p6-firmware: ");
	line_str(&l, a);
	line_dec(&l, seconds);
	line_str(&l, b);
	line_end(&l);
}

/*
 * Whether the range can be had, and what the last start left in it: a panic with the messages before it, or
 * the messages of a start that did not end as asked, each shown once.
 */
static void kept_show(void *fdt, struct fdt_info *in)
{
	struct kept_header *k, *last = NULL;
	struct line l = { .len = 0 };
	const uint64_t *e;
	uint32_t i;
	int marked = 0, held = ram_from_zero(in) < KEPT_BASE + KEPT_SIZE;

	for (i = 0; in->rsv && i + 16 <= in->rsv_len; i += 16)
		held |= overlap(be64(in->rsv + i), be64(in->rsv + i + 8), KEPT_BASE, KEPT_SIZE);
	for (e = rsvmap(fdt); e[1]; e += 2)
		held |= overlap(e[0], e[1], KEPT_BASE, KEPT_SIZE);
	if (held) {
		line_str(&l, "p6-firmware: no text is kept over a restart: its range is not free memory");
		line_end(&l);
		return;
	}
	in->kept.base = KEPT_BASE;
	in->kept.size = KEPT_SIZE;

	for (i = 0; i < KEPT_SLOTS; i++) {
		k = (struct kept_header *)(KEPT_BASE + i * KEPT_SLOT_SIZE);
		if (k->mark != KEPT_MARK)
			continue;
		marked = 1;
		if (kept_holds(k) && (!last || k->start > last->start))
			last = k;
	}
	if (!last) {
		line_str(&l, marked ? "p6-firmware: the text of an earlier start is not shown: its sum is wrong" :
				      "p6-firmware: no text of an earlier start");
		line_end(&l);
		return;
	}
	if (last->state & KEPT_SHOWN) {
		line_str(&l, "p6-firmware: no new text of an earlier start");
		line_end(&l);
		return;
	}
	switch (last->state) {
	case KEPT_ENDED:
		kept_line("the last start ended as asked after ", last->seconds, " s");
		break;
	case KEPT_PANICKED:
		kept_line("the last start panicked after ", last->seconds, " s; its last messages:");
		kept_messages(last);
		kept_line("text of the panic, ", last->panic_length, " bytes:");
		kept_write((const char *)last + KEPT_PANIC_AT, last->panic_length);
		break;
	default:
		kept_line("the last start stopped without a panic after ", last->seconds, " s or more; its last messages:");
		kept_messages(last);
		break;
	}
	if (last->state != KEPT_ENDED) {
		line_str(&l, "\np6-firmware: end of the kept text");
		line_end(&l);
	}
	last->state |= KEPT_SHOWN;
}

/* --- the handoff --- */

static void range_line(const char *what, uint64_t base, uint64_t size)
{
	struct line l = { .len = 0 };

	line_str(&l, "p6-firmware: ");
	line_str(&l, what);
	line_str(&l, " ");
	line_hex(&l, base);
	line_str(&l, " size ");
	line_hex(&l, size);
	line_end(&l);
}

void c_main(void *fdt, uint64_t opal_base, uint64_t opal_entry, uint64_t here)
{
	static struct fdt_info in;
	struct line l = { .len = 0 };
	const struct fdt_hdr *h = fdt;
	struct ofw_range *list;
	struct ofw_table *t = (struct ofw_table *)(p6_ofw_image + OFW_TABLE_OFFSET);
	uint64_t ofw_base = (uint64_t)p6_ofw_image;
	uint64_t ofw_len = (uint64_t)(p6_ofw_image_end - p6_ofw_image);
	uint64_t msr = mfmsr();
	unsigned int i;

	/* before the first line: without OPAL there is no console to say anything on */
	if (fdt && h->magic == 0xd00dfeed)
		opal_by_tree(fdt, &opal_base, &opal_entry);
	p6_opal_base = opal_base;
	p6_opal_entry = opal_entry;

	line_str(&l, "p6-firmware: ");
	line_str(&l, (msr >> 63) ? "64-bit" : "32-bit");
	line_str(&l, " mode, MSR ");
	line_hex(&l, msr);
	line_str(&l, ", OPAL base ");
	line_hex(&l, opal_base);
	line_str(&l, ", entry ");
	line_hex(&l, opal_entry);
	line_str(&l, ", fdt ");
	line_hex(&l, (uint64_t)fdt);
	line_str(&l, ", running at ");
	line_hex(&l, here);
	line_end(&l);

	if (!fdt || h->magic != 0xd00dfeed)
		fail("no flattened device tree (magic 0xd00dfeed) at r3");
	fdt_read(fdt, &in);
	hold_release(fdt, opal_base, opal_entry);
	put_in_place(fdt, &in, here, opal_base, opal_entry);
	big_endian_interrupts();
	thread_settings(fdt);

	/* over low memory, where before this the kernel file, the tree or the image may have lain */
	exc_install();

	/* OpenBIOS's bytes: in place, with its entry table */
	line_str(&l, "p6-firmware: OpenBIOS at ");
	line_hex(&l, ofw_base);
	line_str(&l, ", ");
	line_dec(&l, ofw_len);
	line_str(&l, " bytes, entry ");
	line_hex(&l, (uint64_t)p6_ofw_entry);
	line_end(&l);
	if (ofw_len < OFW_TABLE_OFFSET + sizeof(*t) || t->magic != OFW_TABLE_MAGIC ||
	    t->version != OFW_TABLE_VERSION)
		fail("no entry table PNOF version 5 at OpenBIOS's base + 0x10");

	/* memory */
	for (i = 0; i < in.nmem; i++)
		range_line("memory", in.mem[i].base, in.mem[i].size);
	kept_show(fdt, &in);
	list = table_room((rsv_count(fdt, &in) + 3) * sizeof(*list));
	t->reserved = (uint32_t)(uint64_t)list;
	table_fill(t, list, fdt, (uint64_t)fdt, &in, ((uint64_t)table_next + 4095) & ~4095UL);
	for (i = 0; i < t->nr_reserved; i++)
		range_line("reserved", list[i].base, list[i].size);

	line_str(&l, "p6-firmware: entry table: ram_size ");
	line_hex(&l, t->ram_size);
	line_str(&l, ", initrd ");
	line_hex(&l, t->initrd_start);
	line_str(&l, " size ");
	line_hex(&l, t->initrd_size);
	line_str(&l, ", timebase ");
	line_dec(&l, t->timebase_freq);
	line_end(&l);

	/* OpenBIOS's code and the 32-bit part reach the instruction cache from memory */
	cache_sync(ofw_base, ofw_len);
	cache_sync((uint64_t)p6_p32_image, (uint64_t)(p6_p32_image_end - p6_p32_image));

	line_str(&l, "p6-firmware: dropping to 32-bit mode at ");
	line_hex(&l, (uint64_t)p6_p32_image);
	line_end(&l);
	p6_enter32((uint64_t)p6_p32_image, fdt, opal_base, opal_entry, (uint64_t)p6_ofw_entry, (uint64_t)t);
	power_down();
}
