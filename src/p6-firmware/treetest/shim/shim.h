/*
 * treetest: what OpenBIOS for PowerNV's tree code (arch/ppc/powernv fdt.c, tree970.c, macosx.c) takes from the
 * rest of OpenBIOS and from the processor, given by treetest.c in an ordinary program.
 */
#ifndef TREETEST_SHIM_H
#define TREETEST_SHIM_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t phandle_t;
typedef uint32_t ucell;

phandle_t find_dev(const char *path);
void set_property(phandle_t ph, const char *name, const char *val, int len);
void set_int_property(phandle_t ph, const char *name, uint32_t val);
char *get_property(phandle_t ph, const char *name, int *len);

/* the Forth words the code calls and their stack */
void fword(const char *word);
void push_str(const char *s);
ucell treetest_pop(void);
#define POP()		treetest_pop()
void device_end(void);

/* named by the parts of macosx.c that are not run */
#define PUSH(x)			abort()
#define cell2pointer(x)		((void *)(uintptr_t)(x))
#define flush_icache_range(a, b)	abort()
#define get_path_from_ph(ph)	((char *)NULL)

/* OpenBIOS's printk; the program's own output keeps to lines that do not start with ">> " */
#define printk(...)	printf(">> " __VA_ARGS__)

/*
 * SPR 1023 and the PVR. tree970.c reads the first in a function of its own, mfpir(void), called as mfpir():
 * the definition keeps its body under another name and is never called, the call goes to the program's value.
 */
uint32_t treetest_pir(void);
#define mfpir(a)		treetest_mfpir_##a
#define treetest_mfpir_void	treetest_unused_mfpir(void)
#define treetest_mfpir_		treetest_pir()
#define mfpvr()			0U

#endif
