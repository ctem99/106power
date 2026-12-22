/*
 * P6 firmware layer: entry, from skiboot or from a kexec. Made from src/p13-payload/entry.S.
 *
 * skiboot runs the ELF in place at 0x20000000 (R/tools/ibmpower/skiboot/core/init.c lines 167-215) and
 * enters it through start_kernel (asm/head.S lines 1105-1122) with MSR = HV | SF, MMU off, r3 = device
 * tree, r8 = OPAL base, r9 = OPAL entry (doc/opal-spec.rst lines 133-137).
 *
 * kexec puts the load segment at the lowest free RAM, whatever address the ELF names, and enters its
 * first byte, not the ELF's entry (R/tools/ibmpower/kexec-tools kexec/arch/ppc64/kexec-elf-ppc64.c, the
 * symbol "kernel"; the kernel's own arch/powerpc/kexec/elf_64.c the same), in the same registers
 * (purgatory/arch/ppc64/v2wrap.S, from "master:"), big-endian. The first 0x100 bytes are its ABI ("ABI:"
 * there): they are also copied to address 0, a flag may be written at 0x5c, and threads that wait, each
 * with its number in r3, are sent to 0x60 of that copy. Linux on OPAL has given its other threads back to
 * OPAL before (arch/powerpc/platforms/powernv/setup.c pnv_kexec_cpu_down); one that comes here is given
 * back the same way, so that the layer finds the machine as skiboot leaves it.
 *
 * So _start is the segment's first byte, and what runs up to c_main reaches everything relative to its
 * own address. The image is linked position-independent: its absolute addresses, all R_PPC64_RELATIVE in
 * .rela.dyn (the Makefile checks it), are set here for the address it runs at. main.c then moves
 * what has to move and enters _start again at the linked address.
 */
#include "payload.h"

	.section ".text.entry", "ax"
	.globl	_start
	.type	_start, @function
_start:
	b	p6_master

	/* In the copy at address 0, written by hold_release() in main.c for the threads at 0x60 */
	.org	_start + HOLD_GO
	.quad	0			/* not 0: OPAL's base and entry are there */
	.quad	0			/* HOLD_OPAL_BASE */
	.quad	0			/* HOLD_OPAL_ENTRY */
	.long	0			/* HOLD_COUNT: the threads that came to 0x60 */

	.org	_start + 0x5c
	.long	0

	.org	_start + HOLD_THREADS
	li	%r5, HOLD_COUNT
1:	lwarx	%r6, 0, %r5
	addi	%r6, %r6, 1
	stwcx.	%r6, 0, %r5
	bne-	1b
	or	%r1, %r1, %r1		/* low priority */
1:	ld	%r4, HOLD_GO(0)
	cmpdi	%r4, 0
	beq	1b
	isync
	or	%r2, %r2, %r2		/* medium priority */
	ld	%r2, HOLD_OPAL_BASE(0)
	ld	%r4, HOLD_OPAL_ENTRY(0)
	mtctr	%r4
	li	%r0, OPAL_RETURN_CPU
	bctrl				/* does not return */
2:	b	2b
	.org	_start + HOLD_SIZE

p6_master:
	or	%r2, %r2, %r2		/* medium priority, whatever the caller left */
	mr	%r31, %r3		/* device tree */
	mr	%r30, %r8		/* OPAL base */
	mr	%r29, %r9		/* OPAL entry */

	bcl	20, 31, 1f
1:	mflr	%r28
	addi	%r28, %r28, p6_rel - 1b	/* p6_rel as it runs */

	/* .rela.dyn: each absolute address = its addend, a linked address, + run - linked */
	ld	%r27, p6_rel_start - p6_rel(%r28)
	add	%r27, %r27, %r28	/* _start as it runs */
	LOAD_IMM64(%r26, P6_LINK_BASE)
	sub	%r26, %r27, %r26	/* run - linked */
	ld	%r4, p6_rel_rela - p6_rel(%r28)
	add	%r4, %r4, %r28
	ld	%r5, p6_rel_rela_end - p6_rel(%r28)
	add	%r5, %r5, %r28
1:	cmpld	%r4, %r5
	bge	2f
	ld	%r6, 0(%r4)		/* r_offset */
	ld	%r7, 16(%r4)		/* r_addend */
	add	%r7, %r7, %r26
	stdx	%r7, %r6, %r26
	addi	%r4, %r4, 24
	b	1b
2:
	/* Clear .bss (ld.script aligns both ends to 8); it holds the stacks too. */
	ld	%r4, p6_rel_bss - p6_rel(%r28)
	add	%r4, %r4, %r28
	ld	%r5, p6_rel_bss_end - p6_rel(%r28)
	add	%r5, %r5, %r28
	li	%r0, 0
1:	cmpld	%r4, %r5
	bge	2f
	std	%r0, 0(%r4)
	addi	%r4, %r4, 8
	b	1b
2:
	/* Stack with a terminating back chain */
	ld	%r1, p6_rel_stack - p6_rel(%r28)
	add	%r1, %r1, %r28
	li	%r0, 0
	stdu	%r0, -STACK_FRAME_MIN(%r1)

	/* c_main(fdt, opal_base, opal_entry, run address), called through its descriptor (code, TOC) */
	ld	%r12, p6_rel_main - p6_rel(%r28)
	add	%r12, %r12, %r28
	ld	%r0, 0(%r12)
	ld	%r2, 8(%r12)
	mtctr	%r0
	mr	%r3, %r31
	mr	%r4, %r30
	mr	%r5, %r29
	mr	%r6, %r27
	bctrl

	/* c_main does not return; if it does, stay here. */
3:	b	3b

	/* Distances from p6_rel, fixed when the image is linked */
	.align	3
p6_rel:
p6_rel_start:		.quad	_start - p6_rel
p6_rel_rela:		.quad	__rela_start - p6_rel
p6_rel_rela_end:	.quad	__rela_end - p6_rel
p6_rel_bss:		.quad	__bss_start - p6_rel
p6_rel_bss_end:		.quad	__bss_end - p6_rel
p6_rel_stack:		.quad	p6_stack_top - p6_rel
p6_rel_main:		.quad	c_main - p6_rel
	.size	_start, . - _start

/*
 * The last move, the layer's own, run from a copy outside both places, as it writes over the code that
 * called it: r3 = to, r4 = from, r5 = bytes (a multiple of 8), then _start at r3 with r6 = device tree,
 * r7 = OPAL base, r8 = OPAL entry. Upwards when it goes down in memory, else downwards, so that no
 * doubleword is written over before it is read. Then the caches of the new place. Only relative branches.
 */
	.section ".text"
	.balign	8
	.globl	p6_move_code, p6_move_code_end
p6_move_code:
	srdi	%r0, %r5, 3
	mtctr	%r0
	cmpld	%r3, %r4
	bgt	2f
	li	%r9, 0
1:	ldx	%r0, %r4, %r9
	stdx	%r0, %r3, %r9
	addi	%r9, %r9, 8
	bdnz	1b
	b	3f
2:	addi	%r9, %r5, -8
1:	ldx	%r0, %r4, %r9
	stdx	%r0, %r3, %r9
	addi	%r9, %r9, -8
	bdnz	1b
3:	li	%r9, 0
1:	dcbst	%r3, %r9
	addi	%r9, %r9, 32
	cmpld	%r9, %r5
	blt	1b
	sync
	li	%r9, 0
1:	icbi	%r3, %r9
	addi	%r9, %r9, 32
	cmpld	%r9, %r5
	blt	1b
	sync
	isync
	mtctr	%r3
	mr	%r3, %r6
	mr	%r9, %r8
	mr	%r8, %r7
	bctr
p6_move_code_end:

/* void p6_move_self(void *code, to, from, bytes, fdt, opal_base, opal_entry): enters the copy of
   p6_move_code at 'code' with the other arguments; does not return */
FUNC_START(p6_move_self)
	mtctr	%r3
	mr	%r3, %r4
	mr	%r4, %r5
	mr	%r5, %r6
	mr	%r6, %r7
	mr	%r7, %r8
	mr	%r8, %r9
	bctr
FUNC_END(p6_move_self)

/*
 * void p6_enter32(uint64_t entry32, void *fdt, uint64_t opal_base, uint64_t opal_entry,
 *                 uint64_t ofw_entry, uint64_t table)
 *
 * Enters the 32-bit part the way skiboot's start_kernel32 enters a 32-bit payload
 * (R/tools/ibmpower/skiboot/asm/head.S lines 1105-1127, the hrfid at line 1125): HSRR0 = entry32,
 * HSRR1 = MSR_HV alone (32-bit mode, big-endian, MMU, EE and ME off), r3 = device tree, r8 = OPAL base,
 * r9 = OPAL entry, then hrfid; beside skiboot's registers, r4 = OpenBIOS's entry and r5 = its entry
 * table, both below 4 GiB. Does not return.
 */
FUNC_START(p6_enter32)
	sync
	icbi	0, %r3
	sync
	isync
	mtspr	SPRN_HSRR0, %r3
	LOAD_IMM64(%r10, MSR_HV)
	mtspr	SPRN_HSRR1, %r10
	mr	%r11, %r8		/* table */
	mr	%r3, %r4		/* device tree */
	mr	%r4, %r7		/* OpenBIOS entry */
	mr	%r8, %r5		/* OPAL base */
	mr	%r9, %r6		/* OPAL entry */
	mr	%r5, %r11		/* table */
	hrfid
FUNC_END(p6_enter32)
