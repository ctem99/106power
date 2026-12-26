/*
 * treetest: macosx.c whole, for set_banks and place_parts64, which are static there. What else it calls is
 * never reached.
 */
#include "powernv/macosx.c"
#include <stdlib.h>
#include "treetest.h"

struct powernv_display powernv_display;
struct powernv_io powernv_io;		/* no display, no window above all memory: set_banks takes nothing for them */

void powernv_quiesce(void) { abort(); }
uint32_t powernv_adler32(uint32_t adler, const uint8_t *buf, uint32_t len) { (void)adler; (void)buf; (void)len; abort(); }
void powernv_put_real(uint64_t addr, uint64_t len, const void *src) { (void)addr; (void)len; (void)src; }
void powernv_start_kernel(uint64_t entry, uint32_t args, const void *low, uint32_t low_addr, uint32_t low_len, int mode64)
{
	(void)entry; (void)args; (void)low; (void)low_addr; (void)low_len; (void)mode64;
	abort();
}

/* the banks as the kernel's boot_args would hold them: page numbers and page counts; the number of them */
int treetest_banks(uint32_t top_of_kernel_data, uint32_t (*bank)[2])
{
	static struct boot_args args;
	int i;

	args.topOfKernelData = top_of_kernel_data;
	if (!set_banks(&args))
		return -1;
	for (i = 0; i < MAX_DRAM_BANKS && args.PhysicalDRAM[i].size; i++) {
		bank[i][0] = args.PhysicalDRAM[i].base;
		bank[i][1] = args.PhysicalDRAM[i].size;
	}
	return i;
}

/* what load_kernel64 and powernv_boot_macosx do for a kernel with a segment of 0x30000 bytes at 4 GiB, a driver
   package of 0x12345 bytes and a disk image of 0x200000 */
int treetest_memory(uint32_t top_of_kernel_data)
{
	static const struct part part[BUNDLE_PARTS] = { { NULL, 0 }, { NULL, 0x12345 }, { NULL, 0x200000 } };
	static uint32_t bank[MAX_DRAM_BANKS][2];
	uint64_t fb;

	kernel64 = 1;
	memory_map = powernv_chosen_node("memory-map");
	if (!powernv_memory_open() || !powernv_memory_is_free(0x100000000ULL, 0x30000) ||
	    !powernv_memory_use(0x100000000ULL, 0x30000, KIND_KERNEL) || !place_parts64(part, &fb))
		return 0;
	memory_node = powernv_memory_node();
	/* boot_args' banks are the lesser copy, but the kernel is not started when they cannot be made */
	return memory_node && powernv_memory_low_free(top_of_kernel_data) && treetest_banks(top_of_kernel_data, bank) > 0;
}
