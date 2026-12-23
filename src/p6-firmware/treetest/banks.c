/*
 * treetest: macosx.c whole, for set_banks, which is static there. What else it calls is never reached.
 */
#include "powernv/macosx.c"
#include <stdlib.h>
#include "treetest.h"

struct powernv_display powernv_display;
struct powernv_io powernv_io;		/* no display, no window above all memory: set_banks takes nothing for them */

void powernv_quiesce(void) { abort(); }
void powernv_put_real(uint64_t addr, uint64_t len, const void *src) { (void)addr; (void)len; (void)src; abort(); }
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
