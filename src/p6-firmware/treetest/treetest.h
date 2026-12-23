#ifndef TREETEST_H
#define TREETEST_H
#include <stdint.h>
int treetest_banks(uint32_t top_of_kernel_data, uint32_t (*bank)[2]);
/* the hand-over of a 64-bit kernel, 1 when it was made */
int treetest_memory(uint32_t top_of_kernel_data);
/* the table's list of reserved ranges; layer.c: the 64-bit part's reading of the tree, into the table and list OpenBIOS's code takes */
extern struct powernv_range *treetest_reserved;
void treetest_layer(void *fdt, uint64_t fdt_at, uint64_t image_end);
#endif
