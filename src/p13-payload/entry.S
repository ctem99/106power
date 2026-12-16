/*
 * P13 payload: entry from skiboot.
 *
 * skiboot runs the ELF in place at 0x20000000 (R/tools/ibmpower/skiboot/core/init.c lines 167-215)
 * and enters it through start_kernel (asm/head.S lines 1105-1122) with MSR = HV | SF, MMU off,
 * r3 = device tree, r8 = OPAL base, r9 = OPAL entry (doc/opal-spec.rst lines 133-137). ld.script
 * links the image at the address it runs at, so absolute addresses need no relocation.
 */
#include "payload.h"

	.section ".text.entry", "ax"
	.globl	_start
	.type	_start, @function
_start:
	mr	%r31, %r3		/* device tree */
	mr	%r30, %r8		/* OPAL base */
	mr	%r29, %r9		/* OPAL entry */

	/* Clear .bss (ld.script aligns both ends to 8); it holds the stacks too. */
	LOAD_IMM64(%r4, __bss_start)
	LOAD_IMM64(%r5, __bss_end)
	li	%r0, 0
1:	cmpld	%r4, %r5
	bge	2f
	std	%r0, 0(%r4)
	addi	%r4, %r4, 8
	b	1b
2:
	/* Stack with a terminating back chain */
	LOAD_IMM64(%r1, p13_stack_top)
	li	%r0, 0
	stdu	%r0, -STACK_FRAME_MIN(%r1)

	/* c_main(fdt, opal_base, opal_entry), called through its descriptor (code, TOC) */
	LOAD_IMM64(%r12, c_main)
	ld	%r0, 0(%r12)
	ld	%r2, 8(%r12)
	mtctr	%r0
	mr	%r3, %r31
	mr	%r4, %r30
	mr	%r5, %r29
	bctrl

	/* c_main does not return; if it does, stay here. */
3:	b	3b
	.size	_start, . - _start

/*
 * void p13_enter32(uint64_t entry, void *fdt, uint64_t opal_base, uint64_t opal_entry)
 *
 * Enters the 32-bit part the way skiboot's start_kernel32 enters a 32-bit payload
 * (R/tools/ibmpower/skiboot/asm/head.S lines 1105-1127): HSRR0 = entry, HSRR1 = MSR_HV alone (32-bit
 * mode, big-endian, MMU, EE and ME off), r3 = device tree, r8 = OPAL base, r9 = OPAL entry, then
 * hrfid. Does not return.
 */
	.section ".text"
FUNC_START(p13_enter32)
	sync
	icbi	0, %r3
	sync
	isync
	mtspr	SPRN_HSRR0, %r3
	LOAD_IMM64(%r10, MSR_HV)
	mtspr	SPRN_HSRR1, %r10
	mr	%r3, %r4
	mr	%r8, %r5
	mr	%r9, %r6
	hrfid
FUNC_END(p13_enter32)
