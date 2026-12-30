/*
 * P6 firmware layer: constants shared by the C and assembly files. Made from src/p13-payload/payload.h.
 *
 * OPAL calling rules: R/tools/ibmpower/skiboot-derived/772e6168cf8a/doc/opal-spec.rst lines 146-169
 * (r0 token, r2 OPAL base, r3..r10 arguments; r1 and r13-r31 preserved, r12 scratch; 64-bit HV real
 * mode, big-endian, external interrupts off). R/ is /Volumes/osport/resources.
 */
#ifndef P6_PAYLOAD_H
#define P6_PAYLOAD_H

/* OPAL tokens */
#define OPAL_CONSOLE_WRITE	1	/* doc/opal-api/opal-console-read-write-1-2.rst line 10 */
#define OPAL_CONSOLE_READ	2	/* R/tools/ibmpower/skiboot/include/opal-api.h line 51 */
#define OPAL_CEC_POWER_DOWN	5	/* R/tools/ibmpower/skiboot/include/opal-api.h line 54 */
#define OPAL_POLL_EVENTS	10	/* the same, line 59 */
#define OPAL_START_CPU		41	/* the same, line 90 */
#define OPAL_QUERY_CPU_STATUS	42	/* the same, line 91 */
#define OPAL_RETURN_CPU		69	/* the same, line 118 */
#define OPAL_REINIT_CPUS	70	/* the same, line 119; doc/opal-api/opal-reinit-cpus-70.rst */

/* OPAL_REINIT_CPUS: interrupts to the hypervisor are taken big-endian (the same, line 950) */
#define OPAL_REINIT_CPUS_HILE_BE 1
/* and hash tables in place of radix trees, POWER9 and later (the same, line 959) */
#define OPAL_REINIT_CPUS_MMU_HASH 4

/* OPAL_QUERY_CPU_STATUS's answer for a thread that is not in OPAL (the same, line 420) */
#define OPAL_THREAD_STARTED	1

/* OPAL return codes (R/tools/ibmpower/skiboot/include/opal-api.h lines 10, 12, 22) */
#define OPAL_SUCCESS		0
#define OPAL_BUSY		(-2)
#define OPAL_HARDWARE		(-6)
#define OPAL_BUSY_EVENT		(-12)

/*
 * MSR bits (R/tools/ibmpower/skiboot/include/processor.h lines 10, 11, 27; bit 0 is the most
 * significant): SF 64-bit mode, HV hypervisor state, LE little-endian.
 */
#define MSR_SF			0x8000000000000000
#define MSR_HV			0x1000000000000000
#define MSR_LE			0x0000000000000001
/* the units' own bits (Power ISA 2.07B 3.2.1, Book III-S: bits 50, 38 and 40) */
#define MSR_FP			0x0000000000002000
#define MSR_VEC			0x0000000002000000
#define MSR_VSX			0x0000000000800000

/* SPR numbers (R/tools/ibmpower/ppc64le_hello/ppc-defs.h lines 115-120) */
#define SPRN_SRR0		0x01A
#define SPRN_SRR1		0x01B
#define SPRN_HSPRG0		0x130
#define SPRN_HSPRG1		0x131
#define SPRN_HSRR0		0x13A
#define SPRN_HSRR1		0x13B

/*
 * What an operating system leaves in a thread's own registers when it starts the layer by kexec, and
 * skiboot does not have there (POWER8 User's Manual v1.3, table 3-8, numbers and "Replicated")
 */
#define SPRN_DSISR		18
#define SPRN_DAR		19
#define SPRN_SDR1		25
#define SPRN_CTRLT		152
#define SPRN_FSCR		153
#define SPRN_DAWR		180
#define SPRN_DAWRX		188
#define SPRN_CIABR		187
#define SPRN_HFSCR		190
#define SPRN_VRSAVE		256
#define SPRN_SPRG0		272
#define SPRN_LPCR		318
#define SPRN_PMC5		791
#define SPRN_PMC6		792
#define SPRN_MMCR0		795

/*
 * LPCR as skiboot sets it (R/tools/ibmpower/skiboot/asm/head.S, init_replicated_sprs), without its
 * bits 47:51, PECE, which skiboot's idle loop changes: bit 49 on every thread, bit 50 on the one
 * that starts the payload too (core/cpu.c lines 381-393)
 */
#define LPCR_SKIBOOT		0x0040000000000000
#define LPCR_PECE		0x000000000001f000
#define LPCR_PECE_EE		0x0000000000004000
#define LPCR_PECE_DEC		0x0000000000002000

/* Floating point, and vector and VSX, for problem state (Power ISA 2.07B 6.2.11, bits 63 and 62) */
#define HFSCR_FP_VECTOR		3

/* MMCR0[FC], bit 32: the performance counters stand */
#define MMCR0_FC		0x80000000

/*
 * Exception vectors are copied to real address EXC_COPY_START and up. skiboot copies its own
 * vectors from 0x100 and keeps 0x0-0xff as the boot flag of CPUs still entering it
 * (R/tools/ibmpower/skiboot/core/init.c lines 871-873); the payload does the same.
 */
#define EXC_COPY_START		0x100
#define EXC_COMMON_START	0x1000

/* The address _start is linked for: 0x20000000 + the segment's offset in the ELF, where skiboot runs it */
#define P6_LINK_BASE		0x20001000

/* The first bytes of the image as kexec uses them (entry.S), and what of them is the layer's own */
#define HOLD_GO			0x08
#define HOLD_OPAL_BASE		0x10
#define HOLD_OPAL_ENTRY		0x18
#define HOLD_COUNT		0x20
#define HOLD_THREADS		0x60
#define HOLD_SIZE		0x100

/* Exception frame: what exc-vecs.S saves; struct exc_frame in main.c has the same layout. */
#define EF_GPR(n)		((n) * 8)
#define EF_LR			256
#define EF_CTR			264
#define EF_CR			272
#define EF_XER			280
#define EF_SRR0			288
#define EF_SRR1			296
#define EF_HSRR0		304
#define EF_HSRR1		312
#define EF_VEC			320
#define EF_HV			328	/* set by the handler: 1 returns with hrfid, 0 with rfid */
#define EF_HANDLER		336	/* address of the C handler's function descriptor */
#define EF_SIZE			352

/* ELFv1 (the cross GCC's default for -m64, its BUILD.txt "Defaults") minimum stack frame */
#define STACK_FRAME_MIN		112
#define STK_CR			8
#define STK_LR			16
#define STK_TOC			40

/* The 64-bit side's assembly helpers; the 32-bit part (entry32.S, opal32.S) uses plain labels. */
#if defined(__ASSEMBLER__) && defined(__powerpc64__)

#define LOAD_IMM64(r, e)			\
	lis	r, (e)@highest;			\
	ori	r, r, (e)@higher;		\
	rldicr	r, r, 32, 31;			\
	oris	r, r, (e)@high;			\
	ori	r, r, (e)@l

/* An ELFv1 function: its descriptor in .opd under the name, its code at .L.name. */
#define FUNC_START(name)			\
	.section ".opd", "aw";			\
	.align	3;				\
	.globl	name;				\
	.type	name, @function;		\
name:						\
	.quad	.L.name, .TOC.@tocbase, 0;	\
	.previous;				\
	.align	2;				\
.L.name:

#define FUNC_END(name)				\
	.size	name, . - .L.name

#endif /* __ASSEMBLER__ && __powerpc64__ */

/*
 * The entry table of OpenBIOS for PowerNV (build/openbios-mini/patches/powernv/0001 and, for version 5,
 * 0260: arch/ppc/powernv/powernv.h): at the image base + 0x10, big-endian. OpenBIOS sets magic and version;
 * the payload fills the rest, with the address of its own list of reserved ranges, before it enters the image in 32-bit big-endian mode with MSR[HV] set. The console hooks are
 * 32-bit SysV-ABI functions int f(char *buf, int len) returning the bytes moved, 0 for none now, a
 * negative value on an error; opal_call is int f(const uint64_t args[7], uint32_t token), any OPAL call.
 * The same layout under -m64 and -m32 (each 64-bit field 8-aligned).
 */
#define OFW_TABLE_OFFSET	0x10
#define OFW_TABLE_MAGIC		0x504e4f46	/* "PNOF" */
#define OFW_TABLE_VERSION	5

#ifndef __ASSEMBLER__
#include <stdint.h>

struct ofw_range {
	uint64_t base;
	uint64_t size;
};

struct ofw_table {
	uint32_t magic;			/* 0x00 */
	uint32_t version;		/* 0x04 */
	uint32_t console_write;		/* 0x08 */
	uint32_t console_read;		/* 0x0c */
	uint64_t ram_size;		/* 0x10 bytes of RAM from address 0 */
	uint64_t initrd_start;		/* 0x18 */
	uint64_t initrd_size;		/* 0x20 */
	uint64_t fdt;			/* 0x28 skiboot's flattened tree */
	uint32_t timebase_freq;		/* 0x30 Hz, 0: OpenBIOS's default */
	uint32_t nr_reserved;		/* 0x34 */
	uint32_t reserved;		/* 0x38 address of the list of reserved ranges, in the payload's memory */
	uint32_t kept;			/* 0x3c address of the text kept over a restart (kept.h), 0: none */
	uint32_t opal_call;		/* 0x40 */
	uint32_t kept_size;		/* 0x44 */
};

_Static_assert(sizeof(struct ofw_table) == 0x48, "entry table size");
_Static_assert(__builtin_offsetof(struct ofw_table, console_read) == 0x0c, "console_read");
_Static_assert(__builtin_offsetof(struct ofw_table, ram_size) == 0x10, "ram_size");
_Static_assert(__builtin_offsetof(struct ofw_table, fdt) == 0x28, "fdt");
_Static_assert(__builtin_offsetof(struct ofw_table, timebase_freq) == 0x30, "timebase_freq");
_Static_assert(__builtin_offsetof(struct ofw_table, reserved) == 0x38, "reserved");
_Static_assert(__builtin_offsetof(struct ofw_table, opal_call) == 0x40, "opal_call");
#endif

#endif /* P6_PAYLOAD_H */
