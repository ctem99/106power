/*
 * sl-powernv8 loader: the 32-bit part's entry, where a kernel that returns to its booter lands.
 *
 * sl_enter_kernel (entry.S) sets LR to _start32 before it enters the kernel by hrfid in 32-bit mode
 * with MSR[HV] set; xnu's start.s keeps that LR in r2 (mflr r2 at _start) and returns through it
 * from initUnsupported (mtlr r2; blr). The OPAL base and entry are not in registers then: the 64-bit
 * side writes them into the mailbox below (P32_MAILBOX in payload.h) before it enters the kernel.
 * Built with -m32 -mcpu=power8: std and ld are 64-bit instructions, available in 32-bit mode on a
 * 64-bit processor.
 */
	.section ".text.entry32", "ax"
	.globl	_start32
	.type	_start32, @function
_start32:
	b	1f
	.align	3
	.globl	p32_opal_base
p32_opal_base:		.quad	0	/* P32_BASE + 8 */
	.globl	p32_opal_entry
p32_opal_entry:		.quad	0	/* P32_BASE + 16 */
1:
	/* what the kernel left: r3, r4, r2 (its saved LR), r1 and the MSR, for the report */
	lis	%r10, p32_regs@ha
	addi	%r10, %r10, p32_regs@l
	std	%r3, 0(%r10)
	std	%r4, 8(%r10)
	std	%r2, 16(%r10)
	std	%r1, 24(%r10)
	mfmsr	%r11
	std	%r11, 32(%r10)
	mfspr	%r11, 287		/* PVR */
	std	%r11, 40(%r10)

	lis	%r1, p32_stack_top@ha
	addi	%r1, %r1, p32_stack_top@l
	li	%r0, 0
	stwu	%r0, -16(%r1)

	bl	p32_main
2:	b	2b
	.size	_start32, . - _start32
