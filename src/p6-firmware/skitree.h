/*
 * P6 firmware layer: what the 64-bit part reads out of skiboot's flattened device tree and the part of
 * OpenBIOS's entry table (payload.h) that comes from it: memory size, initrd, tree, timebase rate and
 * reserved ranges. A header of static functions, so that main.c and treetest/, which runs the same code on
 * another machine's tree, take it as it is. Numbers in the tree's blocks are read byte by byte; the tree's
 * header is read as the running machine's words, which on POWER8 is the tree's own order (treetest turns
 * the header round on a little-endian machine). Whoever includes it has fail() and table_room(), cleared
 * memory for the lists, which are as long as the tree makes them. The tree's format stands at the head of
 * main.c.
 */
#ifndef P6_SKITREE_H
#define P6_SKITREE_H

#include <stddef.h>
#include <stdint.h>
#include "payload.h"

static void fail(const char *why);
static void *table_room(size_t bytes);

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

/* --- the skiboot FDT --- */

static uint32_t be32(const void *p)
{
	const uint8_t *b = p;

	return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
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

struct fdt_info {
	uint32_t addr_cells, size_cells;	/* the root's */
	struct ofw_range *mem;			/* every memory range */
	unsigned int nmem;
	uint64_t initrd_start, initrd_end;
	uint8_t *initrd_start_at, *initrd_end_at;	/* the two values in the tree, NULL when not there */
	uint32_t initrd_start_cells, initrd_end_cells;
	const uint8_t *rsv;			/* the root's reserved-ranges */
	uint32_t rsv_len;
	uint32_t timebase;
	struct ofw_range kept;			/* the text kept over a restart, size 0 for none: the caller's */
};

/*
 * One walk over the structure block; the memory ranges are only counted when in->mem is NULL. The root's #address-cells and #size-cells come before its child
 * nodes (properties precede subnodes in the structure block), so a memory node's reg is read with them.
 */
static void fdt_walk(void *fdt, struct fdt_info *in)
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

				for (off = 0; off + step <= reg_len; off += step) {
					if (in->mem) {
						in->mem[in->nmem].base = cells(reg + off, in->addr_cells);
						in->mem[in->nmem].size = cells(reg + off + 4 * in->addr_cells, in->size_cells);
					}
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

/* counts the memory ranges, then lists them; in is all zero before */
static void fdt_read(void *fdt, struct fdt_info *in)
{
	fdt_walk(fdt, in);
	if (!in->nmem)
		return;
	in->mem = table_room(in->nmem * sizeof(*in->mem));
	in->nmem = 0;
	fdt_walk(fdt, in);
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

struct rsv_list {
	struct ofw_range *r;
	unsigned int n, room;
};

static void rsv_add(struct rsv_list *s, uint64_t base, uint64_t size)
{
	unsigned int i, j;

	if (!size)
		return;
	if (s->n == s->room)
		fail("more reserved ranges than were counted");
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

/* the entries of the memory reservation block, which ends with one of size 0 */
static uint64_t *rsvmap(void *fdt)
{
	return (uint64_t *)((uint8_t *)fdt + ((const struct fdt_hdr *)fdt)->off_mem_rsvmap);
}

/* the entries of reserved-ranges and of the reservation block */
static unsigned int rsv_count(void *fdt, const struct fdt_info *in)
{
	const uint8_t *e;
	unsigned int n = in->rsv ? in->rsv_len / 16 : 0;

	for (e = (const uint8_t *)rsvmap(fdt); be64(e + 8); e += 16)
		n++;
	return n;
}

/* --- the entry table --- */

/*
 * The table's values out of the tree; fdt_at is the tree's real address, image_end the end of the layer's
 * own image and lists, which start at 0x20000000. The ranges go to list, room for rsv_count() + 3: the
 * layer's image, the text kept over a restart, skiboot's reserved-ranges, the reservation block without the
 * initrd, and the tree. The caller enters the list's address.
 */
static void table_fill(struct ofw_table *t, struct ofw_range *list, void *fdt, uint64_t fdt_at,
		       const struct fdt_info *in, uint64_t image_end)
{
	struct rsv_list rsv = { .r = list, .n = 0, .room = rsv_count(fdt, in) + 3 };
	const uint8_t *e;
	unsigned int i;

	t->ram_size = ram_from_zero(in);
	if (!t->ram_size)
		fail("no memory from address 0 in the device tree");

	t->initrd_start = 0;
	t->initrd_size = 0;
	if (in->initrd_start_at && in->initrd_end_at && in->initrd_end > in->initrd_start) {
		t->initrd_start = in->initrd_start;
		t->initrd_size = in->initrd_end - in->initrd_start;
	}

	t->fdt = fdt_at;
	t->timebase_freq = in->timebase;

	t->kept = (uint32_t)in->kept.base;
	t->kept_size = (uint32_t)in->kept.size;

	rsv_add(&rsv, 0x20000000, image_end - 0x20000000);
	rsv_add(&rsv, in->kept.base, in->kept.size);
	for (i = 0; in->rsv && i + 16 <= in->rsv_len; i += 16)
		rsv_add(&rsv, be64(in->rsv + i), be64(in->rsv + i + 8));
	for (e = (const uint8_t *)rsvmap(fdt); be64(e + 8); e += 16)
		if (be64(e) != t->initrd_start)
			rsv_add(&rsv, be64(e), be64(e + 8));
	rsv_add(&rsv, fdt_at, ((const struct fdt_hdr *)fdt)->totalsize);
	t->nr_reserved = rsv.n;
}

#endif /* P6_SKITREE_H */
