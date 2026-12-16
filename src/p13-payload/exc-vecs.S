/*
 * P13 payload: exception vectors.
 *
 * Laid out after R/tools/ibmpower/ppc64le_hello/exc-vecs.S: one stub per vector at its offset
 * (offsets of ppc64le_hello/ppc-defs.h lines 164-192), each saving r0, r2 and the vector number to
 * the frame HSPRG0 points at, with the interrupted r1 in HSPRG1, then the common code saving the
 * rest, calling the C handler and returning with rfid or hrfid. The block from EXC_COPY_START to
 * p13_exc_end is copied to the same real addresses by exc_install() in main.c, so it branches only
 * within itself and reaches the handler through the descriptor stored in the frame. One frame, no
 * nesting: an exception inside the handler overwrites the frame.
 */
#include "payload.h"

#define VEC(off)				\
	.org	off;				\
	mtspr	SPRN_HSPRG1, %r1;		\
	mfspr	%r1, SPRN_HSPRG0;		\
	std	%r0, EF_GPR(0)(%r1);		\
	std	%r2, EF_GPR(2)(%r1);		\
	li	%r0, off;			\
	std	%r0, EF_VEC(%r1);		\
	b	exc_common

	.section ".p13vec", "ax"
	.globl	p13_exc_base
p13_exc_base:
	VEC(0x100)	/* system reset */
	VEC(0x200)	/* machine check */
	VEC(0x300)	/* data storage */
	VEC(0x380)	/* data segment */
	VEC(0x400)	/* instruction storage */
	VEC(0x480)	/* instruction segment */
	VEC(0x500)	/* external */
	VEC(0x600)	/* alignment */
	VEC(0x700)	/* program */
	VEC(0x800)	/* floating-point unavailable */
	VEC(0x900)	/* decrementer */
	VEC(0x980)	/* hypervisor decrementer */
	VEC(0xA00)	/* directed privileged doorbell */
	VEC(0xB00)	/* reserved */
	VEC(0xC00)	/* system call */
	VEC(0xD00)	/* trace */
	VEC(0xE00)	/* hypervisor data storage */
	VEC(0xE20)	/* hypervisor instruction storage */
	VEC(0xE40)	/* hypervisor emulation assistance */
	VEC(0xE60)	/* hypervisor maintenance */
	VEC(0xE80)	/* directed hypervisor doorbell */
	VEC(0xEA0)	/* reserved */
	VEC(0xEC0)	/* reserved */
	VEC(0xEE0)	/* implementation specific */
	VEC(0xF00)	/* performance monitor */
	VEC(0xF20)	/* vector unavailable */
	VEC(0xF40)	/* VSX unavailable */
	VEC(0xF60)	/* facility unavailable */
	VEC(0xF80)	/* hypervisor facility unavailable */

/* The registers back from the frame at r1, r1 last; returns with rfid or hrfid after it. */
	.macro	exc_restore
	ld	%r0, EF_SRR0(%r1)
	mtspr	SPRN_SRR0, %r0
	ld	%r0, EF_SRR1(%r1)
	mtspr	SPRN_SRR1, %r0
	ld	%r0, EF_HSRR0(%r1)
	mtspr	SPRN_HSRR0, %r0
	ld	%r0, EF_HSRR1(%r1)
	mtspr	SPRN_HSRR1, %r0
	ld	%r0, EF_LR(%r1)
	mtlr	%r0
	ld	%r0, EF_CTR(%r1)
	mtctr	%r0
	ld	%r0, EF_XER(%r1)
	mtxer	%r0
	ld	%r0, EF_CR(%r1)
	mtcrf	0xff, %r0
	.irp	n, 2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	ld	%r\n, EF_GPR(\n)(%r1)
	.endr
	ld	%r0, EF_GPR(0)(%r1)
	ld	%r1, EF_GPR(1)(%r1)
	.endm

	.org	EXC_COMMON_START
exc_common:
	.irp	n, 3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	std	%r\n, EF_GPR(\n)(%r1)
	.endr
	mfspr	%r0, SPRN_HSPRG1
	std	%r0, EF_GPR(1)(%r1)
	mflr	%r0
	std	%r0, EF_LR(%r1)
	mfctr	%r0
	std	%r0, EF_CTR(%r1)
	mfcr	%r0
	std	%r0, EF_CR(%r1)
	mfxer	%r0
	std	%r0, EF_XER(%r1)
	mfspr	%r0, SPRN_SRR0
	std	%r0, EF_SRR0(%r1)
	mfspr	%r0, SPRN_SRR1
	std	%r0, EF_SRR1(%r1)
	mfspr	%r0, SPRN_HSRR0
	std	%r0, EF_HSRR0(%r1)
	mfspr	%r0, SPRN_HSRR1
	std	%r0, EF_HSRR1(%r1)
	li	%r0, 0
	std	%r0, EF_HV(%r1)

	/* exc_handler(frame) on the stack below the frame, through its descriptor */
	mr	%r31, %r1
	ld	%r12, EF_HANDLER(%r31)
	ld	%r0, 0(%r12)
	ld	%r2, 8(%r12)
	mtctr	%r0
	addi	%r1, %r31, -STACK_FRAME_MIN
	li	%r0, 0
	std	%r0, 0(%r1)
	mr	%r3, %r31
	bctrl
	mr	%r1, %r31

	ld	%r0, EF_HV(%r1)
	cmpdi	%r0, 0
	bne	1f
	exc_restore
	rfid
1:	exc_restore
	hrfid
	.globl	p13_exc_end
p13_exc_end:

/* A trap for exc_install's check: the handler steps over p13_test_trap_insn. */
	.section ".text"
FUNC_START(p13_test_trap)
	.globl	p13_test_trap_insn
p13_test_trap_insn:
	trap
	blr
FUNC_END(p13_test_trap)
