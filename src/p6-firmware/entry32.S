/*
 * P6 firmware layer: entry of the 32-bit part. Made from src/p13-payload/entry32.S.
 *
 * p6_enter32 (entry.S) reaches it through hrfid with MSR = MSR_HV (32-bit mode, big-endian, real mode),
 * r3 = device tree, r8 = OPAL base, r9 = OPAL entry, as skiboot's start_kernel32 enters a 32-bit
 * payload (R/tools/ibmpower/skiboot/asm/head.S lines 1105-1127), and r4 = OpenBIOS's entry, r5 = its
 * entry table. The OPAL values are kept whole, as doublewords, for opal32.S. Built with -m32
 * -mcpu=power8: std is a 64-bit instruction, available in 32-bit mode on a 64-bit processor.
 */
	.section ".text.entry32", "ax"
	.globl	_start32
	.type	_start32, @function
_start32:
	lis	%r10, p32_fdt@ha
	addi	%r10, %r10, p32_fdt@l
	std	%r3, 0(%r10)
	lis	%r10, p32_opal_base@ha
	addi	%r10, %r10, p32_opal_base@l
	std	%r8, 0(%r10)
	lis	%r10, p32_opal_entry@ha
	addi	%r10, %r10, p32_opal_entry@l
	std	%r9, 0(%r10)

	/* Stack with a terminating back chain (SysV 32-bit ABI, 16-byte aligned) */
	lis	%r1, p32_stack_top@ha
	addi	%r1, %r1, p32_stack_top@l
	li	%r0, 0
	stwu	%r0, -16(%r1)

	/* p32_main(ofw_entry, table) */
	mr	%r3, %r4
	mr	%r4, %r5
	bl	p32_main

	/* p32_main does not return; if it does, stay here. */
1:	b	1b
	.size	_start32, . - _start32
