/*
 * treetest: the layer's 64-bit part as far as it reads the tree (skitree.h), filling the entry table and the
 * list OpenBIOS's code reads, here as in the layer. Prints the lines main.c prints.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "skitree.h"
#include "treetest.h"

/* powernv.h's structures under this side's names, the layouts asserted on both */
extern struct ofw_table powernv_table;
extern struct ofw_range powernv_reserved[OFW_MAX_RESERVED];

static void fail(const char *why)
{
	printf("p6-firmware: stop: %s\n", why);
	exit(3);
}

static void line(const char *what, uint64_t base, uint64_t size)
{
	printf("p6-firmware: %s 0x%016llx size 0x%016llx\n", what, (unsigned long long)base, (unsigned long long)size);
}

void treetest_layer(void *fdt, uint64_t fdt_at, uint64_t image_end)
{
	static struct fdt_info in;
	struct ofw_table *t = &powernv_table;
	unsigned int i;

	fdt_read(fdt, &in);
	for (i = 0; i < in.nmem; i++)
		line("memory", in.mem[i].base, in.mem[i].size);
	table_fill(t, powernv_reserved, fdt, fdt_at, &in, image_end);
	for (i = 0; i < t->nr_reserved; i++)
		line("reserved", powernv_reserved[i].base, powernv_reserved[i].size);
	printf("p6-firmware: entry table: ram_size 0x%016llx, initrd 0x%016llx size 0x%016llx, timebase %u\n",
	       (unsigned long long)t->ram_size, (unsigned long long)t->initrd_start,
	       (unsigned long long)t->initrd_size, t->timebase_freq);
}
