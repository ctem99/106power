#ifndef TREETEST_H
#define TREETEST_H
#include <stdint.h>
int treetest_banks(uint32_t top_of_kernel_data, uint32_t (*bank)[2]);
/* layer.c: the 64-bit part's reading of the tree, into the table and list OpenBIOS's code takes */
void treetest_layer(void *fdt, uint64_t fdt_at, uint64_t image_end);
#endif
