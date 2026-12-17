/*
 * sl-powernv8 loader: entry from skiboot, and the jump into the Mach-O kernel.
 *
 * Copied from the P13 payload (src/p13-payload/entry.S). skiboot runs the ELF in place at 0x20000000
 * (R/tools/ibmpower/skiboot/core/init.c lines 167-215) and enters it through start_kernel
 * (asm/head.S lines 1105-1122) with MSR = HV | SF, MMU off, r3 = device tree, r8 = OPAL base,
 * r9 = OPAL entry (doc/opal-spec.rst lines 133-137).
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
3:	b	3b
	.size	_start, . - _start

/*
 * void sl_enter_kernel(uint64_t entry, uint64_t boot_args, uint64_t ret32)
 *
 * Enters the kernel as wiiMac's loader does (R/os/src/macosx/wiiMac/src/main.c lines 155-167:
 * MSR = 0x1000, ME only; r3 = boot_args, r4 = 0x4D4F5358 "MOSX"), here through hrfid as skiboot's
 * start_kernel32 enters a 32-bit payload (asm/head.S lines 1105-1127): HSRR0 = entry,
 * HSRR1 = MSR_HV | MSR_ME (32-bit mode, big-endian, MMU, EE off). LR = ret32, the 32-bit part's
 * entry, so that a kernel that returns to its booter (xnu start.s initUnsupported: mtlr r2; blr)
 * lands there. Does not return.
 */
	.section ".text"
FUNC_START(sl_enter_kernel)
	sync
	isync
	mtspr	SPRN_HSRR0, %r3
	LOAD_IMM64(%r10, MSR_HV | MSR_ME)
	mtspr	SPRN_HSRR1, %r10
	mtlr	%r5
	mr	%r3, %r4
	lis	%r4, 0x4D4F		/* "MO" */
	ori	%r4, %r4, 0x5358	/* "SX" */
	hrfid
FUNC_END(sl_enter_kernel)
