/*
 * P6 firmware layer: the C side of the 64-bit part. Made from src/p13-payload/main.c (console,
 * exceptions, OPAL calls). Writes its line to the OPAL console, gives waiting threads back to OPAL, moves
 * the kernel file, the device tree and itself where they have to be ("the places" below), after which it
 * starts again; then installs the exception vectors for its
 * own run, reads skiboot's flattened device tree, fills OpenBIOS's entry table (payload.h) with the
 * memory size, the initrd range, the FDT, the timebase rate and the reserved ranges, then drops to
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
long opal_query_cpu_status(uint64_t server, uint8_t *status);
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

/* --- strings --- */

static size_t str_len(const char *s)
{
	size_t n = 0;

	while (s[n])
		n++;
	return n;
}

static int str_eq(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

/* a node name without its unit address: "memory@0" matches "memory" */
static int name_is(const char *name, const char *base)
{
	while (*base && *name == *base) {
		name++;
		base++;
	}
	return !*base && (!*name || *name == '@');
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
	l->len = 0;
}

/* --- machine state --- */

static uint64_t mfmsr(void)
{
	uint64_t v;

	__asm__ volatile("mfmsr %0" : "=r"(v));
	return v;
}

static uint64_t mftb(void)
{
	uint64_t v;

	__asm__ volatile("mftb %0" : "=r"(v));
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

/* --- the skiboot FDT --- */

static uint32_t be32(const void *p)
{
	return *(const uint32_t *)p;	/* big-endian host */
}

static uint64_t be64(const void *p)
{
	return ((uint64_t)be32(p) << 32) | be32((const uint8_t *)p + 4);
}

/* a number of 'cells' 32-bit cells (1 or 2) */
static uint64_t cells(const void *p, uint32_t ncells)
{
	return ncells == 2 ? be64(p) : be32(p);
}

struct fdt_hdr {
	uint32_t magic, totalsize, off_dt_struct, off_dt_strings, off_mem_rsvmap, version,
		 last_comp_version, boot_cpuid_phys, size_dt_strings, size_dt_struct;
};

#define MAX_MEM		16

struct fdt_info {
	uint32_t addr_cells, size_cells;	/* the root's */
	struct ofw_range mem[MAX_MEM];
	unsigned int nmem;
	uint64_t initrd_start, initrd_end;
	uint8_t *initrd_start_at, *initrd_end_at;	/* the two values in the tree, NULL when not there */
	uint32_t initrd_start_cells, initrd_end_cells;
	const uint8_t *rsv;			/* the root's reserved-ranges */
	uint32_t rsv_len;
	uint32_t timebase;
};

/*
 * One walk over the structure block. The root's #address-cells and #size-cells come before its child
 * nodes (properties precede subnodes in the structure block), so a memory node's reg is read with them.
 */
static void fdt_read(void *fdt, struct fdt_info *in)
{
	const struct fdt_hdr *h = fdt;
	const uint8_t *p = (const uint8_t *)fdt + h->off_dt_struct;
	const uint8_t *end = p + h->size_dt_struct;
	const char *strs = (const char *)fdt + h->off_dt_strings;
	int depth = 0, in_chosen = 0, in_cpus = 0, in_cpu = 0, is_memory = 0;
	const uint8_t *reg = NULL;
	uint32_t reg_len = 0;

	in->addr_cells = 2;
	in->size_cells = 1;
	while (p < end) {
		uint32_t tok = be32(p);

		p += 4;
		if (tok == 1) {			/* BEGIN_NODE */
			const char *name = (const char *)p;

			depth++;
			if (depth == 2) {
				in_chosen = name_is(name, "chosen");
				in_cpus = name_is(name, "cpus");
				is_memory = 0;
				reg = NULL;
			}
			if (depth == 3)
				in_cpu = in_cpus;
			p += (str_len(name) + 4) & ~3UL;
		} else if (tok == 2) {		/* END_NODE */
			if (depth == 2 && is_memory && reg) {
				uint32_t step = 4 * (in->addr_cells + in->size_cells), off;

				for (off = 0; off + step <= reg_len && in->nmem < MAX_MEM; off += step) {
					in->mem[in->nmem].base = cells(reg + off, in->addr_cells);
					in->mem[in->nmem].size = cells(reg + off + 4 * in->addr_cells, in->size_cells);
					in->nmem++;
				}
			}
			if (depth == 2)
				in_chosen = in_cpus = is_memory = 0;
			if (depth == 3)
				in_cpu = 0;
			depth--;
		} else if (tok == 3) {		/* PROP */
			uint32_t plen = be32(p), nameoff = be32(p + 4);
			const char *pname = strs + nameoff;
			const uint8_t *v = p + 8;

			if (depth == 1) {
				if (str_eq(pname, "#address-cells") && plen == 4)
					in->addr_cells = be32(v);
				else if (str_eq(pname, "#size-cells") && plen == 4)
					in->size_cells = be32(v);
				else if (str_eq(pname, "reserved-ranges")) {
					in->rsv = v;
					in->rsv_len = plen;
				}
			} else if (depth == 2) {
				if (str_eq(pname, "device_type") && str_eq((const char *)v, "memory"))
					is_memory = 1;
				else if (str_eq(pname, "reg")) {
					reg = v;
					reg_len = plen;
				} else if (in_chosen && str_eq(pname, "linux,initrd-start") && (plen == 8 || plen == 4)) {
					in->initrd_start = cells(v, plen / 4);
					in->initrd_start_at = (uint8_t *)v;
					in->initrd_start_cells = plen / 4;
				} else if (in_chosen && str_eq(pname, "linux,initrd-end") && (plen == 8 || plen == 4)) {
					in->initrd_end = cells(v, plen / 4);
					in->initrd_end_at = (uint8_t *)v;
					in->initrd_end_cells = plen / 4;
				}
			} else if (depth == 3 && in_cpu && !in->timebase &&
				   str_eq(pname, "timebase-frequency") && (plen == 4 || plen == 8)) {
				in->timebase = (uint32_t)cells(v, plen / 4);
			}
			p += 8 + ((plen + 3) & ~3U);
		} else if (tok == 4) {		/* NOP */
			continue;
		} else {			/* END or anything else */
			break;
		}
	}
	if (in->addr_cells < 1 || in->addr_cells > 2 || in->size_cells < 1 || in->size_cells > 2)
		in->nmem = 0;
}

/* The bytes of RAM from address 0: the memory ranges joined as far as they run on without a gap. */
static uint64_t ram_from_zero(const struct fdt_info *in)
{
	uint64_t top = 0;
	int grown = 1;

	while (grown) {
		unsigned int i;

		grown = 0;
		for (i = 0; i < in->nmem; i++) {
			uint64_t b = in->mem[i].base, e = b + in->mem[i].size;

			if (b <= top && e > top) {
				top = e;
				grown = 1;
			}
		}
	}
	return top;
}

/* --- reserved ranges: sorted, overlapping or touching ones joined --- */

#define MAX_RSV		32

struct rsv_list {
	struct ofw_range r[MAX_RSV];
	unsigned int n;
};

static void rsv_add(struct rsv_list *s, uint64_t base, uint64_t size)
{
	unsigned int i, j;

	if (!size)
		return;
	if (s->n == MAX_RSV)
		fail("more than 32 reserved ranges");
	for (i = 0; i < s->n && s->r[i].base <= base; i++)
		;
	for (j = s->n; j > i; j--)
		s->r[j] = s->r[j - 1];
	s->r[i].base = base;
	s->r[i].size = size;
	s->n++;
	/* join neighbours */
	for (i = 0; i + 1 < s->n;) {
		uint64_t e0 = s->r[i].base + s->r[i].size;

		if (s->r[i + 1].base <= e0) {
			uint64_t e1 = s->r[i + 1].base + s->r[i + 1].size;

			if (e1 > e0)
				s->r[i].size = e1 - s->r[i].base;
			for (j = i + 1; j + 1 < s->n; j++)
				s->r[j] = s->r[j + 1];
			s->n--;
		} else {
			i++;
		}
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

/* --- the places --- */

/*
 * What must lie somewhere: this image at P6_LINK_BASE, with OpenBIOS's memory behind it up to OFW_MEM_END;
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

static struct span taken[128];
static unsigned int ntaken;

static int overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
	return an && bn && a < b + bn && b < a + an;
}

static void take(uint64_t base, uint64_t size)
{
	if (ntaken == sizeof(taken) / sizeof(taken[0]))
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
	       !overlap(base, size, LAYER_BASE, OFW_MEM_END - LAYER_BASE);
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

/* the entries of the memory reservation block, which ends with one of size 0 */
static uint64_t *rsvmap(void *fdt)
{
	return (uint64_t *)((uint8_t *)fdt + ((const struct fdt_hdr *)fdt)->off_mem_rsvmap);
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
	static struct rsv_list rsv;
	struct line l = { .len = 0 };
	const struct fdt_hdr *h = fdt;
	struct ofw_table *t = (struct ofw_table *)(p6_ofw_image + OFW_TABLE_OFFSET);
	uint64_t ofw_base = (uint64_t)p6_ofw_image;
	uint64_t ofw_len = (uint64_t)(p6_ofw_image_end - p6_ofw_image);
	uint64_t ram, msr = mfmsr();
	const uint64_t *e;
	unsigned int i;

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
	    t->version < 1 || t->version > OFW_TABLE_VERSION)
		fail("no entry table PNOF version 1 or 2 at OpenBIOS's base + 0x10");

	/* memory */
	for (i = 0; i < in.nmem; i++)
		range_line("memory", in.mem[i].base, in.mem[i].size);
	ram = ram_from_zero(&in);
	if (!ram)
		fail("no memory from address 0 in the device tree");
	t->ram_size = ram;

	/* the initrd */
	t->initrd_start = 0;
	t->initrd_size = 0;
	if (in.initrd_start_at && in.initrd_end_at && in.initrd_end > in.initrd_start) {
		t->initrd_start = in.initrd_start;
		t->initrd_size = in.initrd_end - in.initrd_start;
	}

	t->fdt = (uint64_t)fdt;
	t->timebase_freq = in.timebase;

	/* reserved: the payload's own image, skiboot's reserved-ranges, the FDT */
	rsv_add(&rsv, 0x20000000, (uint64_t)p6_image_end - 0x20000000);
	for (i = 0; in.rsv && i + 16 <= in.rsv_len; i += 16)
		rsv_add(&rsv, be64(in.rsv + i), be64(in.rsv + i + 8));
	for (e = rsvmap(fdt); e[1]; e += 2)
		if (e[0] != t->initrd_start)
			rsv_add(&rsv, e[0], e[1]);
	rsv_add(&rsv, (uint64_t)fdt, h->totalsize);
	if (rsv.n > OFW_MAX_RESERVED)
		fail("more reserved ranges than the entry table holds (8)");
	t->nr_reserved = rsv.n;
	for (i = 0; i < rsv.n; i++) {
		t->reserved[i] = rsv.r[i];
		range_line("reserved", rsv.r[i].base, rsv.r[i].size);
	}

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
