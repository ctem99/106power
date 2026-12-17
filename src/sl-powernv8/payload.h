/*
 * P13 payload: constants shared by the C and assembly files.
 *
 * OPAL calling rules: R/tools/ibmpower/skiboot-derived/772e6168cf8a/doc/opal-spec.rst lines 146-169
 * (r0 token, r2 OPAL base, r3..r10 arguments; r1 and r13-r31 preserved, r12 scratch; 64-bit HV real
 * mode, big-endian, external interrupts off). R/ is /Volumes/osport/resources.
 */
#ifndef P13_PAYLOAD_H
#define P13_PAYLOAD_H

/* OPAL tokens */
#define OPAL_CONSOLE_WRITE	1	/* doc/opal-api/opal-console-read-write-1-2.rst line 10 */
#define OPAL_CEC_POWER_DOWN	5	/* R/tools/ibmpower/skiboot/include/opal-api.h line 54 */

/* OPAL return codes (R/tools/ibmpower/skiboot/include/opal-api.h lines 10, 12, 22) */
#define OPAL_SUCCESS		0
#define OPAL_BUSY		(-2)
#define OPAL_BUSY_EVENT		(-12)

/*
 * MSR bits (R/tools/ibmpower/skiboot/include/processor.h lines 10, 11, 27; bit 0 is the most
 * significant): SF 64-bit mode, HV hypervisor state, LE little-endian.
 */
#define MSR_SF			0x8000000000000000
#define MSR_HV			0x1000000000000000
#define MSR_LE			0x0000000000000001
#define MSR_ME			0x0000000000001000	/* processor.h line 18, PPC_BIT(51) */

/* SPR numbers (R/tools/ibmpower/ppc64le_hello/ppc-defs.h lines 115-120) */
#define SPRN_SRR0		0x01A
#define SPRN_SRR1		0x01B
#define SPRN_HSPRG0		0x130
#define SPRN_HSPRG1		0x131
#define SPRN_HSRR0		0x13A
#define SPRN_HSRR1		0x13B

/*
 * Exception vectors are copied to real address EXC_COPY_START and up. skiboot copies its own
 * vectors from 0x100 and keeps 0x0-0xff as the boot flag of CPUs still entering it
 * (R/tools/ibmpower/skiboot/core/init.c lines 871-873); the payload does the same.
 */
#define EXC_COPY_START		0x100

/* sl-powernv8: the 32-bit part's OPAL mailbox (entry32.S): two doublewords after its first branch */
#define P32_MAILBOX_OPAL_BASE	8
#define P32_MAILBOX_OPAL_ENTRY	16
#define EXC_COMMON_START	0x1000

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
#endif /* P13_PAYLOAD_H */
