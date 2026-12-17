/*
 * sl-powernv8 loader: the 64-bit side. Loads a 32-bit PowerPC Mach-O kernel (mach_kernel's ppc slice,
 * passed with QEMU's -initrd) at its segments' addresses, builds a boot_args and an Apple flattened
 * device tree the way wiiMac's loader does, optionally patches the kernel image in memory, and enters
 * the kernel in 32-bit big-endian mode with MSR[HV] set by hrfid.
 *
 * Made from a copy of the P13 payload (src/p13-payload/main.c: console, exceptions, OPAL calls).
 * Sources of the formats:
 *  - Mach-O: mach_header (magic 0xfeedface, cputype 18 = CPU_TYPE_POWERPC), LC_SEGMENT (1),
 *    LC_UNIXTHREAD (5) with PPC_THREAD_STATE (flavor 1: srr0, srr1, r0..r31, ...): read the way
 *    R/os/src/macosx/wiiMac/src/macho_decoder.c lines 178-217, 247-256 reads them.
 *  - boot_args: xnu-1456.1.26 pexpert/pexpert/ppc/boot.h lines 12-51 (Revision 2, Version 2).
 *  - flattened device tree: xnu-1456.1.26 pexpert/pexpert/device_tree.h (DeviceTreeNodeProperty:
 *    32-byte name, 32-bit length, value padded to 4 bytes; DeviceTreeNode: nProperties, nChildren),
 *    written as wiiMac's device_tree.c lines 13-60 writes it.
 *  - the flattened device tree skiboot passes (FDT, magic 0xd00dfeed): devicetree-specification,
 *    structure block tokens 1 BEGIN_NODE, 2 END_NODE, 3 PROP, 4 NOP, 9 END.
 * The skiboot FDT gives the kernel image (/chosen linux,initrd-start and -end), the loader options and
 * the kernel command line (/chosen bootargs), and the timebase and clock frequencies of the first cpu.
 */
#include <stddef.h>
#include <stdint.h>
#include "payload.h"

uint64_t p13_opal_base;
uint64_t p13_opal_entry;

extern char p13_exc_base[], p13_exc_end[];
extern char p13_p32_image[];
void sl_enter_kernel(uint64_t entry, uint64_t boot_args, uint64_t ret32);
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

_Static_assert(offsetof(struct exc_frame, handler) == EF_HANDLER, "EF_HANDLER");
_Static_assert(sizeof(struct exc_frame) == EF_SIZE, "EF_SIZE");

static struct {
	uint8_t stack[16384];
	struct exc_frame frame;
} exc_area __attribute__((aligned(16)));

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

static int str_prefix(const char *s, const char *p)
{
	while (*p)
		if (*s++ != *p++)
			return 0;
	return 1;
}

/* --- console --- */

struct line {
	char buf[200];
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
	int shift = 60;

	line_str(l, "0x");
	while (shift > 0 && !((v >> shift) & 0xf))
		shift -= 4;
	for (; shift >= 0; shift -= 4)
		if (l->len < (int64_t)sizeof(l->buf))
			l->buf[l->len++] = digits[(v >> shift) & 0xf];
}

static void line_dec(struct line *l, uint64_t v)
{
	char tmp[24];
	int n = 0;

	do {
		tmp[n++] = (char)('0' + v % 10);
		v /= 10;
	} while (v);
	while (n-- && l->len < (int64_t)sizeof(l->buf))
		l->buf[l->len++] = tmp[n];
}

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

#define SAY(l)	(line_str((l), "sl-powernv8: "))

static void power_down(void)
{
	for (;;)
		opal_cec_power_down(0);
}

static void fail(const char *why)
{
	struct line l = { .len = 0 };

	SAY(&l);
	line_str(&l, "stop: ");
	line_str(&l, why);
	line_end(&l);
	power_down();
}

static uint64_t mfmsr(void)
{
	uint64_t v;

	__asm__ volatile("mfmsr %0" : "=r"(v));
	return v;
}

static uint32_t mfpvr(void)
{
	uint64_t v;

	__asm__ volatile("mfpvr %0" : "=r"(v));
	return (uint32_t)v;
}

/* --- exceptions (while the loader runs; the kernel's own vectors replace these) --- */

static int vector_is_hv(uint64_t vec)
{
	return vec == 0x980 || vec == 0xE00 || vec == 0xE20 || vec == 0xE40 ||
	       vec == 0xE60 || vec == 0xE80 || vec == 0xF80;
}

void exc_handler(struct exc_frame *f);

void exc_handler(struct exc_frame *f)
{
	struct line l = { .len = 0 };

	f->hv = vector_is_hv(f->vec);
	SAY(&l);
	line_str(&l, "unexpected exception in the loader at vector ");
	line_hex(&l, f->vec);
	line_str(&l, ", SRR0 ");
	line_hex(&l, f->hv ? f->hsrr0 : f->srr0);
	line_str(&l, ", SRR1 ");
	line_hex(&l, f->hv ? f->hsrr1 : f->srr1);
	line_end(&l);
	power_down();
}

static void cache_sync(uint64_t start, uint64_t len)
{
	uint64_t a;

	for (a = start & ~127ULL; a < start + len; a += 128)
		__asm__ volatile("dcbst 0, %0" : : "r"(a) : "memory");
	__asm__ volatile("sync" : : : "memory");
	for (a = start & ~127ULL; a < start + len; a += 128)
		__asm__ volatile("icbi 0, %0" : : "r"(a) : "memory");
	__asm__ volatile("sync; isync" : : : "memory");
}

static void exc_install(void)
{
	uint8_t *dst = (uint8_t *)EXC_COPY_START;
	const uint8_t *src = (const uint8_t *)p13_exc_base + EXC_COPY_START;
	uint64_t len = (uint64_t)(p13_exc_end - p13_exc_base) - EXC_COPY_START;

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

struct fdt_hdr {
	uint32_t magic, totalsize, off_dt_struct, off_dt_strings, off_mem_rsvmap, version,
		 last_comp_version, boot_cpuid_phys, size_dt_strings, size_dt_struct;
};

/*
 * Finds property 'prop' in the first node whose path matches: 'node' is a node name at depth 1
 * ("chosen"), or the prefix of a node name at depth 2 under 'parent' ("cpus" / "PowerPC,POWER8").
 */
static const void *fdt_prop(const void *fdt, const char *parent, const char *node, const char *prop,
			    uint32_t *len)
{
	const struct fdt_hdr *h = fdt;
	const uint8_t *p = (const uint8_t *)fdt + h->off_dt_struct;
	const char *strs = (const char *)fdt + h->off_dt_strings;
	int depth = 0, match = 0, pmatch = 0;

	if (h->magic != 0xd00dfeed)
		return NULL;
	for (;;) {
		uint32_t tok = be32(p);

		p += 4;
		if (tok == 1) {			/* BEGIN_NODE */
			const char *name = (const char *)p;

			depth++;
			if (depth == 2)
				pmatch = parent ? str_eq(name, parent) : 0;
			if (!parent)
				match = depth == 2 && str_eq(name, node);
			else
				match = depth == 3 && pmatch && str_prefix(name, node);
			p += (str_len(name) + 4) & ~3UL;
		} else if (tok == 2) {		/* END_NODE */
			depth--;
			match = 0;
		} else if (tok == 3) {		/* PROP */
			uint32_t plen = be32(p), nameoff = be32(p + 4);

			if (match && str_eq(strs + nameoff, prop)) {
				*len = plen;
				return p + 8;
			}
			p += 8 + ((plen + 3) & ~3U);
		} else if (tok == 4) {		/* NOP */
			continue;
		} else {			/* END or anything else */
			return NULL;
		}
	}
}

static uint64_t fdt_num(const void *v, uint32_t len)
{
	if (len == 8)
		return ((uint64_t)be32(v) << 32) | be32((const uint8_t *)v + 4);
	if (len == 4)
		return be32(v);
	return 0;
}

/* --- Apple flattened device tree (xnu pexpert/pexpert/device_tree.h) --- */

static uint8_t *dt_cur;

static uint32_t *dt_node(uint32_t nprops, uint32_t nchildren)
{
	uint32_t *n = (uint32_t *)dt_cur;

	n[0] = nprops;
	n[1] = nchildren;
	dt_cur += 8;
	return n;
}

static void dt_prop(const char *name, const void *val, uint32_t len)
{
	size_t i, n = str_len(name);

	memset(dt_cur, 0, 32);
	for (i = 0; i < n && i < 31; i++)
		dt_cur[i] = (uint8_t)name[i];
	*(uint32_t *)(dt_cur + 32) = len;
	dt_cur += 36;
	memcpy(dt_cur, val, len);
	memset(dt_cur + len, 0, ((len + 3) & ~3U) - len);
	dt_cur += (len + 3) & ~3U;
}

static void dt_str(const char *name, const char *s)
{
	dt_prop(name, s, (uint32_t)str_len(s) + 1);
}

static void dt_u32(const char *name, uint32_t v)
{
	dt_prop(name, &v, 4);
}

static void dt_pair(const char *name, uint32_t a, uint32_t b)
{
	uint32_t v[2] = { a, b };

	dt_prop(name, v, 8);
}

/* --- boot_args (xnu-1456.1.26 pexpert/pexpert/ppc/boot.h lines 12-51) --- */

struct boot_args32 {
	uint16_t Revision, Version;
	char CommandLine[256];
	struct { uint32_t base, size; } PhysicalDRAM[26];
	struct { uint32_t v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth; } Video;
	uint32_t machineType, deviceTreeP, deviceTreeLength, topOfKernelData, exdata, exdatalen;
};

_Static_assert(sizeof(struct boot_args32) == 2 + 2 + 256 + 26 * 8 + 24 + 24, "boot_args size");

/* --- the kernel --- */

#define MH_MAGIC	0xfeedface
#define CPU_TYPE_PPC	18
#define LC_SEGMENT	1
#define LC_UNIXTHREAD	5

/* Memory the loader gives the kernel, and the frame buffer outside it */
#define DRAM_TOP	0x1E000000ULL	/* below the loader (0x20000000) and OPAL (0x30000000) */
#define FB_BASE		0x1E000000ULL
#define FB_WIDTH	1024
#define FB_HEIGHT	768
#define FB_DEPTH	32

struct seg {
	char name[17];
	uint32_t vmaddr, vmsize, fileoff, filesize;
};

static struct seg segs[16];
static int nsegs;

/*
 * Patches of the kernel image in memory, chosen with sl.patch=<name>[,<name>...] in bootargs (QEMU
 * -append); the rest of bootargs is the kernel command line. pvr970, dcbz32, hvrfid, noscc and dseg
 * are described above their functions; tests/sl-powernv8/boot.sh runs with all five.
 */
static char opt_patch[128];
static char kernel_cmdline[256];

static int patch_on(const char *name)
{
	const char *p = opt_patch;
	size_t n = str_len(name);

	while (*p) {
		size_t i = 0;

		while (p[i] && p[i] != ',')
			i++;
		if (i == n && str_prefix(p, name))
			return 1;
		p += i;
		if (*p == ',')
			p++;
	}
	return 0;
}

static void parse_bootargs(const char *s, uint32_t len)
{
	size_t k = 0;
	uint32_t i = 0;

	while (i < len && s[i]) {
		uint32_t j = i;

		while (j < len && s[j] && s[j] != ' ')
			j++;
		if (j - i > 9 && str_prefix(s + i, "sl.patch=")) {
			uint32_t m, o = 0;

			for (m = i + 9; m < j && o < sizeof(opt_patch) - 1; m++)
				opt_patch[o++] = s[m];
			opt_patch[o] = 0;
		} else if (j > i) {
			if (k && k < sizeof(kernel_cmdline) - 1)
				kernel_cmdline[k++] = ' ';
			for (; i < j && k < sizeof(kernel_cmdline) - 1; i++)
				kernel_cmdline[k++] = s[i];
		}
		i = j;
		while (i < len && s[i] == ' ')
			i++;
	}
	kernel_cmdline[k] = 0;
}

static void say_patch(const char *what, uint64_t addr, uint32_t old, uint32_t new)
{
	struct line l = { .len = 0 };

	SAY(&l);
	line_str(&l, "patch ");
	line_str(&l, what);
	line_str(&l, " at ");
	line_hex(&l, addr);
	line_str(&l, ": ");
	line_hex(&l, old);
	line_str(&l, " -> ");
	line_hex(&l, new);
	line_end(&l);
}

static void patch_word(const char *what, uint64_t addr, uint32_t new)
{
	uint32_t *w = (uint32_t *)addr;

	say_patch(what, addr, *w, new);
	*w = new;
	cache_sync(addr, 4);
}

/*
 * pvr970: the 970 entry of xnu's processor_types (start.s lines 1226-1243 in xnu-1456.1.26: filter
 * 0xFFFF0000, version PROCESSOR_VERSION_970 0x0039, revision 0) made to match the running PVR's
 * version, as osx360 does for Xenon's 0x0071 (osx360-openbios macosx/xnu.c lines 210-275).
 */
static void patch_pvr970(uint32_t lo, uint32_t hi)
{
	uint32_t a, pvr = mfpvr();

	for (a = lo; a + 56 <= hi; a += 4) {
		uint32_t *e = (uint32_t *)(uint64_t)a;

		if (e[0] == 0xFFFF0000 && e[1] == 0x00390000) {
			patch_word("pvr970 (processor_types 970 entry, version)", a + 4,
				   (pvr & 0xFFFF0000));
			return;
		}
	}
	fail("pvr970: no 970 entry (0xFFFF0000, 0x0039, 0) in the kernel text");
}

/* --- the kernel's symbols (LC_SYMTAB of the image as passed: nlist entries of 12 bytes) --- */

#define LC_SYMTAB	2

static const uint8_t *kimg;
static uint64_t kimg_size;

static uint32_t macho_sym(const char *name)
{
	uint32_t ncmds = be32(kimg + 16), off = 28, i;

	for (i = 0; i < ncmds && off + 24 <= kimg_size; i++) {
		if (be32(kimg + off) == LC_SYMTAB) {
			uint32_t symoff = be32(kimg + off + 8), nsyms = be32(kimg + off + 12);
			uint32_t stroff = be32(kimg + off + 16), k;

			for (k = 0; k < nsyms; k++) {
				const uint8_t *n = kimg + symoff + 12 * k;

				if (!(n[4] & 0xe0) && str_eq((const char *)kimg + stroff + be32(n), name))
					return be32(n + 8);
			}
			return 0;
		}
		off += be32(kimg + off + 4);
	}
	return 0;
}

/* The first place in [start, start + range) where 'n' words equal 'pat', or 0. */
static uint32_t find_words(uint32_t start, uint32_t range, const uint32_t *pat, int n)
{
	uint32_t a;
	int k;

	for (a = start; a + 4 * n <= start + range; a += 4) {
		for (k = 0; k < n; k++)
			if (((const uint32_t *)(uint64_t)a)[k] != pat[k])
				break;
		if (k == n)
			return a;
	}
	return 0;
}

static uint32_t b_to(uint32_t from, uint32_t to)
{
	return 0x48000000 | ((to - from) & 0x03FFFFFC);
}

/*
 * dcbz32: mapalc1 and mapalc2 (xnu-1456.1.26 osfmk/ppc/hw_vm.s lines 4948-4949, 5003-5006) clear a
 * 64- or 128-byte mapping with 32-byte dcbz, "even on 64-bit machines because the mapping may not be
 * 128-byte aligned"; on the 970 dcbz clears 32 bytes, on POWER8 a whole 128-byte line, which clears
 * the mapping block's header and its neighbours. As osx360 does for Xenon (osx360-openbios
 * macosx/xnu.c lines 325-535), each dcbz group becomes a branch to std loops placed in the 32-bit
 * paths of hw_hash_init and hw_setup_trans, which a 64-bit processor never runs (hw_vm.s lines 5043,
 * 5112: bt++ pf64Bitb), and a branch back.
 */
static void patch_dcbz32(void)
{
	static const uint32_t f1[] = { 0x38E60020, 0x7C0667EC, 0x7C0767EC };
	static const uint32_t f2[] = { 0x38E60020, 0x39060040, 0x39260060,
				       0x7C0667EC, 0x7C0767EC, 0x7C0867EC, 0x7C0967EC };
	static const uint32_t h1[] = { 0x816B0004 };	/* lwz r11,4(r11): hw_hash_init 32-bit path */
	static const uint32_t h2[] = { 0x39200000 };	/* li r9,0: hw_setup_trans 32-bit path */
	uint32_t s1 = macho_sym("_mapalc1"), s2 = macho_sym("_mapalc2");
	uint32_t s3 = macho_sym("_hw_hash_init"), s4 = macho_sym("_hw_setup_trans");
	uint32_t a1, a2, t1, t2, k;
	uint32_t *w;

	if (!s1 || !s2 || !s3 || !s4)
		fail("dcbz32: _mapalc1, _mapalc2, _hw_hash_init or _hw_setup_trans not in the symbol table");
	a1 = find_words(s1, 0x200, f1, 3);
	a2 = find_words(s2, 0x200, f2, 7);
	t1 = find_words(s3, 0x200, h1, 1);
	t2 = find_words(s4, 0x200, h2, 1);
	if (!a1 || !a2 || !t1 || !t2)
		fail("dcbz32: a pattern of mapalc1, mapalc2, hw_hash_init or hw_setup_trans not found");

	/* t1: add r6,r6,r12; li r7,0; std r7,0..56(r6); b a1+4 */
	w = (uint32_t *)(uint64_t)t1;
	w[0] = 0x7CC66214;
	w[1] = 0x38E00000;
	for (k = 0; k < 8; k++)
		w[2 + k] = 0xF8E60000 | (8 * k);
	w[10] = b_to(t1 + 40, a1 + 4);
	cache_sync(t1, 44);
	patch_word("dcbz32 (mapalc1: b to the std loop in hw_hash_init)", a1, b_to(a1, t1));
	patch_word("dcbz32 (mapalc1 dcbz)", a1 + 4, 0x60000000);
	patch_word("dcbz32 (mapalc1 dcbz)", a1 + 8, 0x60000000);

	/* t2: add r6,r6,r12; li r7,0; std r7,0..120(r6); b a2+4 */
	w = (uint32_t *)(uint64_t)t2;
	w[0] = 0x7CC66214;
	w[1] = 0x38E00000;
	for (k = 0; k < 16; k++)
		w[2 + k] = 0xF8E60000 | (8 * k);
	w[18] = b_to(t2 + 72, a2 + 4);
	cache_sync(t2, 76);
	patch_word("dcbz32 (mapalc2: b to the std loop in hw_setup_trans)", a2, b_to(a2, t2));
	for (k = 1; k < 7; k++)
		patch_word("dcbz32 (mapalc2 addi/dcbz)", a2 + 4 * k, 0x60000000);
}

/*
 * hvrfid: xnu does not keep MSR[HV] in the MSR images it returns to with rfid, and on POWER8 an rfid
 * from hypervisor state with SRR1[HV] clear leaves hypervisor state, after which the kernel's own
 * hypervisor-privileged instructions (mfspr HID0 in the exception path) take a privileged-instruction
 * program interrupt. As osx360 does for Xenon (osx360-openbios macosx/xnu.c lines 538-700: switch_in,
 * EmulExit's exception exit, the interrupt return's 32- and 64-bit epilogues, Leopard patterns), the
 * HV bit is set in the SRR1 value before each of these rfid.
 */
static uint32_t find_masked(uint32_t start, uint32_t range, const uint32_t *pat, const uint32_t *mask,
			    int n)
{
	uint32_t a;
	int k;

	for (a = start; a + 4 * n <= start + range; a += 4) {
		for (k = 0; k < n; k++)
			if ((((const uint32_t *)(uint64_t)a)[k] & mask[k]) != pat[k])
				break;
		if (k == n)
			return a;
	}
	return 0;
}

static void patch_words(const char *what, uint32_t at, const uint32_t *w, int n)
{
	int k;

	for (k = 0; k < n; k++)
		patch_word(what, at + 4 * k, w[k]);
}

static void patch_hvrfid(void)
{
	static const uint32_t f_sw[] = { 0x7C832378, 0x7CBA03A6, 0x7CDB03A6, 0x40E20008, 0x4C000064,
					 0x4C000024 };
	static const uint32_t r_sw[] = { 0x38600001, 0x7866E0CE, 0x7C832378, 0x7CBA03A6, 0x7CDB03A6,
					 0x4C000024 };
	static const uint32_t f_ex[] = { 0x806D01B8, 0x7E9A03A6, 0x7EBB03A6, 0x41FB0008, 0x4C000064,
					 0x4C000024 };
	static const uint32_t r_ex[] = { 0x38600001, 0x7875E0CE, 0x806D01B8, 0x7E9A03A6, 0x7EBB03A6,
					 0x4C000024 };
	static const uint32_t f_32[] = { 0x7FF243A6, 0x7FF342A6, 0x4C000064, 0x00000000 };
	static const uint32_t m_32[] = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF };
	static const uint32_t f_64[] = { 0x7F3A03A6, 0xE8000000, 0x7D1B03A6, 0xE8000000 };
	static const uint32_t m_64[] = { 0xFFFFFFFF, 0xFF000000, 0xFFFFFFFF, 0xFF000000 };
	uint32_t sw = macho_sym("_switch_in"), ee = macho_sym("_EmulExit");
	uint32_t a, o32, o64, r32[4];

	if (!sw || !ee)
		fail("hvrfid: _switch_in or _EmulExit not in the symbol table");
	if (!(a = find_words(sw, 0x200, f_sw, 6)))
		fail("hvrfid: the rfid pattern of switch_in not found");
	patch_words("hvrfid (switch_in: SRR1 |= HV)", a, r_sw, 6);
	if (!(a = find_words(ee, 0x1000, f_ex, 6)))
		fail("hvrfid: the exception rfid pattern of EmulExit not found");
	patch_words("hvrfid (EmulExit exception exit: SRR1 |= HV)", a, r_ex, 6);
	if (!(o32 = find_masked(ee, 0x1000, f_32, m_32, 4)))
		fail("hvrfid: the 32-bit interrupt epilogue of EmulExit not found");
	if (!(o64 = find_masked(o32, 0x1000, f_64, m_64, 4)))
		fail("hvrfid: the 64-bit interrupt epilogue of EmulExit not found");
	/* the 32-bit epilogue (rfi, never run on a 64-bit processor) becomes: li r6,1; rldimi r8,r6,60,3;
	   mtsrr1 r8; b o64+12; the 64-bit epilogue's mtsrr1 r8 becomes b o32 */
	r32[0] = 0x38C00001;
	r32[1] = 0x78C8E0CE;
	r32[2] = 0x7D1B03A6;
	r32[3] = b_to(o32 + 12, o64 + 12);
	patch_words("hvrfid (interrupt return: SRR1 |= HV)", o32, r32, 4);
	patch_word("hvrfid (interrupt return: b to it)", o64 + 8, b_to(o64 + 8, o32));
}

/*
 * noscc: PE_find_scc looks for the mac-io or dbdma node to place the SCC and panics without one
 * ("Can't find this machine's io base address", xnu-1456.1.26 pexpert/ppc/pe_identify_machine.c,
 * get_io_base_addr); PE_init_kprintf calls it (pexpert/ppc/pe_kprintf.c line 98). powernv8 has no
 * SCC, so PE_find_scc returns 0 (li r3,0; blr), as osx360 has it, and kprintf goes to the console.
 */
static void patch_noscc(void)
{
	uint32_t a = macho_sym("_PE_find_scc");

	if (!a)
		fail("noscc: _PE_find_scc not in the symbol table");
	patch_word("noscc (PE_find_scc: li r3,0)", a, 0x38600000);
	patch_word("noscc (PE_find_scc: blr)", a + 4, 0x4E800020);
}

/*
 * dseg: a Data Segment interrupt leaves DSISR undefined (Power ISA 2.07B section 6.5.4, "DSISR Set to
 * an undefined value"); QEMU leaves it as the last DSI set it (target/ppc/mmu-hash64.c lines
 * 1093-1095). handleDSeg turns the fault into a DSI and handlePF loads the SLB entry only when the
 * DSISR's dsiMiss bit (0x40000000, osfmk/ppc/proc_reg.h lines 163-164) is clear (hw_vm.s lines
 * 3705-3709, 3995, 4015), so a stale dsiMiss gives an endless segment fault. handleDSeg also clears
 * dsiMiss in the saved DSISR: li r11,T_DATA_ACCESS; stw r11,saveexception(r13); lwz r0,savedsisr(r13);
 * rlwinm r0,r0,0,2,0; stw r0,savedsisr(r13); b handlePF, in the alignment padding before handleISeg.
 */
static void patch_dseg(void)
{
	static const uint32_t f[] = { 0x3960000C, 0x916D01B8 };
	uint32_t a = macho_sym("_handleDSeg"), pf = macho_sym("_handlePF"), w[4];
	int k;

	if (!a || !pf)
		fail("dseg: _handleDSeg or _handlePF not in the symbol table");
	if (!find_words(a, 8, f, 2) || ((const uint32_t *)(uint64_t)a)[2] != b_to(a + 8, pf))
		fail("dseg: handleDSeg is not li r11,T_DATA_ACCESS; stw r11,saveexception(r13); b handlePF");
	for (k = 3; k < 6; k++)
		if (((const uint32_t *)(uint64_t)a)[k] != 0x60000000)
			fail("dseg: no padding after handleDSeg");
	w[0] = 0x800D01B4;		/* lwz r0,436(r13): savedsisr */
	w[1] = 0x54000080;		/* rlwinm r0,r0,0,2,0: clear dsiMiss */
	w[2] = 0x900D01B4;		/* stw r0,436(r13) */
	w[3] = b_to(a + 20, pf);
	patch_words("dseg (handleDSeg: clear dsiMiss)", a + 8, w, 4);
}

static uint32_t load_kernel(const uint8_t *img, uint64_t size, uint32_t *top)
{
	const uint32_t *mh = (const uint32_t *)img;
	uint32_t ncmds, off, i, entry = 0, end = 0;
	struct line l = { .len = 0 };

	if (size < 28 || mh[0] != MH_MAGIC || mh[1] != CPU_TYPE_PPC)
		fail("the -initrd image is not a 32-bit PowerPC Mach-O (magic 0xfeedface, cputype 18)");
	ncmds = mh[4];
	off = 28;
	for (i = 0; i < ncmds && off + 8 <= size; i++) {
		uint32_t cmd = be32(img + off), cmdsize = be32(img + off + 4);

		if (cmd == LC_SEGMENT && nsegs < 16) {
			struct seg *s = &segs[nsegs++];
			const uint8_t *c = img + off;
			int k;

			for (k = 0; k < 16; k++)
				s->name[k] = (char)c[8 + k];
			s->name[16] = 0;
			s->vmaddr = be32(c + 24);
			s->vmsize = be32(c + 28);
			s->fileoff = be32(c + 32);
			s->filesize = be32(c + 36);
			if ((uint64_t)s->fileoff + s->filesize > size)
				fail("a segment runs past the end of the image");
			if ((uint64_t)s->vmaddr + s->vmsize > DRAM_TOP)
				fail("a segment lies above the memory given to the kernel");
			if (s->vmsize) {
				memcpy((void *)(uint64_t)s->vmaddr, img + s->fileoff,
				       s->filesize < s->vmsize ? s->filesize : s->vmsize);
				if (s->filesize < s->vmsize)
					memset((void *)(uint64_t)(s->vmaddr + s->filesize), 0,
					       s->vmsize - s->filesize);
				cache_sync(s->vmaddr, s->vmsize);
			}
			if (s->vmaddr + s->vmsize > end && s->vmsize)
				end = s->vmaddr + s->vmsize;
			SAY(&l);
			line_str(&l, "segment ");
			line_str(&l, s->name);
			line_str(&l, " at ");
			line_hex(&l, s->vmaddr);
			line_str(&l, " size ");
			line_hex(&l, s->vmsize);
			line_str(&l, " from file ");
			line_hex(&l, s->fileoff);
			line_str(&l, "+");
			line_hex(&l, s->filesize);
			line_end(&l);
		} else if (cmd == LC_UNIXTHREAD) {
			/* flavor, count, then PPC_THREAD_STATE: srr0 first */
			if (be32(img + off + 8) != 1)
				fail("LC_UNIXTHREAD is not PPC_THREAD_STATE (flavor 1)");
			entry = be32(img + off + 16);
		}
		off += cmdsize;
	}
	if (!entry)
		fail("no LC_UNIXTHREAD entry in the kernel");
	*top = end;
	return entry;
}

static uint32_t build_tree(uint8_t *base, uint32_t tb, uint32_t cpuclk, uint32_t ba, uint32_t ba_len)
{
	static const char compat[] = "PowerMac7,2\0MacRISC4\0Power Macintosh";
	int i, nseg = 0;
	char nm[32];

	for (i = 0; i < nsegs; i++)
		if (segs[i].vmsize)
			nseg++;
	dt_cur = base;

	dt_node(6, 4);				/* / */
	dt_str("name", "device-tree");
	dt_str("model", "PowerMac7,2");
	dt_prop("compatible", compat, sizeof(compat));
	dt_u32("#address-cells", 1);
	dt_u32("#size-cells", 1);
	dt_u32("clock-frequency", 133333333);

	dt_node(3, 1);				/* /cpus */
	dt_str("name", "cpus");
	dt_u32("#address-cells", 1);
	dt_u32("#size-cells", 0);
	dt_node(14, 0);				/* /cpus/PowerPC,G5@0 */
	dt_str("name", "PowerPC,G5");
	dt_u32("reg", 0);
	dt_str("device_type", "cpu");
	dt_u32("cpu-version", mfpvr());
	dt_u32("clock-frequency", cpuclk);
	dt_u32("timebase-frequency", tb);
	dt_u32("bus-frequency", 133333333 * 8);
	dt_u32("d-cache-size", 64 * 1024);
	dt_u32("i-cache-size", 32 * 1024);
	dt_u32("d-cache-block-size", 128);
	dt_u32("i-cache-block-size", 128);
	dt_u32("d-cache-sets", 128);
	dt_u32("i-cache-sets", 128);
	dt_u32("reservation-granularity", 128);

	dt_node(3, 0);				/* /memory */
	dt_str("name", "memory");
	dt_str("device_type", "memory");
	dt_pair("reg", 0, (uint32_t)DRAM_TOP);

	dt_node(1, 1);				/* /chosen */
	dt_str("name", "chosen");
	dt_node(4 + nseg, 0);			/* /chosen/memory-map: name, BootArgs, FrameBuffer, the segments, DeviceTree */
	dt_str("name", "memory-map");
	dt_pair("BootArgs", ba, ba_len);
	dt_pair("FrameBuffer", (uint32_t)FB_BASE, FB_WIDTH * FB_HEIGHT * (FB_DEPTH / 8));
	for (i = 0; i < nsegs; i++) {
		size_t k, n;

		if (!segs[i].vmsize)
			continue;
		memcpy(nm, "Kernel-", 7);
		n = str_len(segs[i].name);
		for (k = 0; k < n && 7 + k < 31; k++)
			nm[7 + k] = segs[i].name[k];
		nm[7 + k] = 0;
		dt_pair(nm, segs[i].vmaddr, segs[i].vmsize);
	}
	/* the tree's own extent, written last as BootX's "DeviceTree" entry is */
	dt_pair("DeviceTree", (uint32_t)(uint64_t)base, 0);

	dt_node(2, 0);				/* /options */
	dt_str("name", "options");
	dt_str("boot-args", kernel_cmdline);

	return (uint32_t)(dt_cur - base);
}

void c_main(void *fdt, uint64_t opal_base, uint64_t opal_entry)
{
	struct line l = { .len = 0 };
	const void *v;
	uint32_t len, tb = 512000000, cpuclk = 0, entry, kend, ba, dtlen;
	uint64_t rd_start = 0, rd_end = 0;
	struct boot_args32 *args;
	uint8_t *p32 = (uint8_t *)p13_p32_image;

	p13_opal_base = opal_base;
	p13_opal_entry = opal_entry;

	SAY(&l);
	line_str(&l, "64-bit loader, MSR ");
	line_hex(&l, mfmsr());
	line_str(&l, ", PVR ");
	line_hex(&l, mfpvr());
	line_str(&l, ", OPAL base ");
	line_hex(&l, opal_base);
	line_str(&l, ", fdt ");
	line_hex(&l, (uint64_t)fdt);
	line_end(&l);

	exc_install();

	if ((v = fdt_prop(fdt, NULL, "chosen", "linux,initrd-start", &len)))
		rd_start = fdt_num(v, len);
	if ((v = fdt_prop(fdt, NULL, "chosen", "linux,initrd-end", &len)))
		rd_end = fdt_num(v, len);
	if ((v = fdt_prop(fdt, NULL, "chosen", "bootargs", &len)))
		parse_bootargs(v, len);
	if ((v = fdt_prop(fdt, "cpus", "PowerPC,POWER", "timebase-frequency", &len)))
		tb = (uint32_t)fdt_num(v, len);
	if ((v = fdt_prop(fdt, "cpus", "PowerPC,POWER", "clock-frequency", &len)))
		cpuclk = (uint32_t)fdt_num(v, len);

	SAY(&l);
	line_str(&l, "kernel image (initrd) ");
	line_hex(&l, rd_start);
	line_str(&l, "-");
	line_hex(&l, rd_end);
	line_str(&l, ", timebase ");
	line_dec(&l, tb);
	line_str(&l, " Hz, cpu clock ");
	line_dec(&l, cpuclk);
	line_str(&l, " Hz");
	line_end(&l);
	SAY(&l);
	line_str(&l, "patches: ");
	line_str(&l, opt_patch[0] ? opt_patch : "none");
	line_str(&l, "; kernel command line: \"");
	line_str(&l, kernel_cmdline);
	line_str(&l, "\"");
	line_end(&l);
	if (!rd_start || rd_end <= rd_start)
		fail("no kernel image: pass mach_kernel's ppc slice with -initrd");

	kimg = (const uint8_t *)rd_start;
	kimg_size = rd_end - rd_start;
	entry = load_kernel(kimg, kimg_size, &kend);

	if (patch_on("pvr970"))
		patch_pvr970(0x0000e000, kend);
	if (patch_on("dcbz32"))
		patch_dcbz32();
	if (patch_on("hvrfid"))
		patch_hvrfid();
	if (patch_on("noscc"))
		patch_noscc();
	if (patch_on("dseg"))
		patch_dseg();

	/* boot_args and the device tree right after the kernel, page aligned */
	ba = (kend + 0xFFF) & ~0xFFFU;
	args = (struct boot_args32 *)(uint64_t)ba;
	memset(args, 0, sizeof(*args));
	args->Revision = 2;
	args->Version = 2;
	memcpy(args->CommandLine, kernel_cmdline, str_len(kernel_cmdline) + 1);
	/* Version 2: banks in page numbers (xnu-1456.1.26 osfmk/ppc/ppc_vm_init.c lines 154-159, 181-183) */
	args->PhysicalDRAM[0].base = 0;
	args->PhysicalDRAM[0].size = (uint32_t)(DRAM_TOP >> 12);
	args->Video.v_baseAddr = (uint32_t)FB_BASE;
	args->Video.v_display = 0;		/* text console */
	args->Video.v_rowBytes = FB_WIDTH * (FB_DEPTH / 8);
	args->Video.v_width = FB_WIDTH;
	args->Video.v_height = FB_HEIGHT;
	args->Video.v_depth = FB_DEPTH;
	args->machineType = 0;
	args->deviceTreeP = ba + 0x1000;
	dtlen = build_tree((uint8_t *)(uint64_t)(ba + 0x1000), tb, cpuclk ? cpuclk : 3000000000U, ba,
			   sizeof(*args));
	/* the DeviceTree entry, the last property of /chosen/memory-map: its length now known */
	{
		uint8_t *t = (uint8_t *)(uint64_t)(ba + 0x1000);
		uint32_t k;

		for (k = 0; k + 44 <= dtlen; k += 4)
			if (str_eq((const char *)t + k, "DeviceTree") && be32(t + k + 32) == 8) {
				((uint32_t *)(t + k + 36))[1] = dtlen;
				break;
			}
	}
	args->deviceTreeLength = dtlen;
	args->topOfKernelData = (ba + 0x1000 + dtlen + 0xFFF) & ~0xFFFU;
	memset((void *)FB_BASE, 0, FB_WIDTH * FB_HEIGHT * (FB_DEPTH / 8));

	SAY(&l);
	line_str(&l, "boot_args at ");
	line_hex(&l, ba);
	line_str(&l, ", device tree ");
	line_hex(&l, args->deviceTreeP);
	line_str(&l, "+");
	line_hex(&l, dtlen);
	line_str(&l, ", topOfKernelData ");
	line_hex(&l, args->topOfKernelData);
	line_str(&l, ", frame buffer ");
	line_hex(&l, FB_BASE);
	line_end(&l);

	/* the 32-bit part's OPAL mailbox, for a kernel that returns to its booter */
	*(uint64_t *)(p32 + P32_MAILBOX_OPAL_BASE) = opal_base;
	*(uint64_t *)(p32 + P32_MAILBOX_OPAL_ENTRY) = opal_entry;
	cache_sync((uint64_t)p32, 64);

	SAY(&l);
	line_str(&l, "entering the kernel at ");
	line_hex(&l, entry);
	line_str(&l, " in 32-bit mode, MSR ");
	line_hex(&l, MSR_HV | MSR_ME);
	line_str(&l, ", r3 = boot_args ");
	line_hex(&l, ba);
	line_str(&l, ", r4 = \"MOSX\"");
	line_end(&l);
	sl_enter_kernel(entry, ba, (uint64_t)p32);
	power_down();
}
