/*
 * The entry, the call into OPAL and the interrupt vectors. Little-endian code, but for the bytes of to_little.S and one
 * word of each vector.
 */
#include "payload.h"

	.abiversion 2

/* skiboot enters big-endian with r3 = device tree, r8 = OPAL's base, r9 = OPAL's entry (its doc/opal-spec.rst) */
	.section ".text.entry", "ax", @progbits
	.globl	_start
_start:
	.incbin	"to_little.bin"
	.globl	little_endian_from_here
little_endian_from_here:
	lis	%r2, .TOC.@ha
	addi	%r2, %r2, .TOC.@l
	lis	%r10, opal_base@ha
	std	%r8, opal_base@l(%r10)
	lis	%r10, opal_entry@ha
	std	%r9, opal_entry@l(%r10)
	lis	%r1, stack_top - 64@ha
	addi	%r1, %r1, stack_top - 64@l
	li	%r0, 0
	std	%r0, 0(%r1)
	bl	payload_main
	nop
	b	.

/*
 * int64_t opal_call(token, a1, a2, a3)
 * OPAL takes the token in r0, its base in r2, the arguments from r3 on and the return address in LR, and is entered with
 * MSR[LE] and MSR[EE] clear; it returns with the result in r3 and MSR[LE] clear (doc/opal-spec.rst, "OPAL calls").
 */
	.text
	.globl	opal_call
	.type	opal_call, @function
opal_call:
	mflr	%r0
	std	%r0, 16(%r1)
	mfcr	%r0
	std	%r0, 8(%r1)
	std	%r2, 24(%r1)
	mr	%r0, %r3
	mr	%r3, %r4
	mr	%r4, %r5
	mr	%r5, %r6
	lis	%r11, opal_return@ha
	addi	%r11, %r11, opal_return@l
	mtlr	%r11
	lis	%r11, opal_entry@ha
	ld	%r11, opal_entry@l(%r11)
	mtsrr0	%r11
	mfmsr	%r11
	clrrdi	%r11, %r11, 1
	mtsrr1	%r11
	lis	%r11, opal_base@ha
	ld	%r2, opal_base@l(%r11)
	rfid
opal_return:
	.incbin	"to_little.bin"
	ld	%r2, 24(%r1)
	ld	%r0, 8(%r1)
	mtcr	%r0
	ld	%r0, 16(%r1)
	mtlr	%r0
	blr
	.size	opal_call, . - opal_call

	.globl	take_trap
	.type	take_trap, @function
take_trap:
	.globl	test_trap
test_trap:
	trap
	blr
	.size	take_trap, . - take_trap

/*
 * The vectors, copied to 0x100 and on. HSPRG0 holds the frame's address.
 * The first word is "tdi 0, 0, 0x48", which never traps, when it is read little-endian, and "b .+8" when it is read
 * big-endian: an interrupt that comes big-endian stops at the third word, a big-endian "b .".
 */
	.balign	0x100
	.globl	vectors_start, vectors_end
vectors_start:
	.set	vector, VECTOR_FIRST
	.rept	(VECTOR_END - VECTOR_FIRST) / VECTOR_SIZE
	.balign	VECTOR_SIZE
	.long	0x08000048
	b	1f
	.long	0x00000048
1:	mtspr	SPR_HSPRG1, %r1
	mfspr	%r1, SPR_HSPRG0
	std	%r3, 3*8(%r1)
	mfctr	%r3
	std	%r3, FRAME_CTR(%r1)
	ld	%r3, FRAME_COMMON(%r1)
	mtctr	%r3
	li	%r3, vector
	bctr
	.set	vector, vector + VECTOR_SIZE
	.endr
	.balign	VECTOR_SIZE
vectors_end:

	.globl	exception_common
	.type	exception_common, @function
exception_common:
	std	%r3, FRAME_VECTOR(%r1)
	std	%r0, 0(%r1)
	mfspr	%r3, SPR_HSPRG1
	std	%r3, 1*8(%r1)
	std	%r2, 2*8(%r1)
	.irp	n, 4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	std	%r\n, \n*8(%r1)
	.endr
	mfsrr0	%r3
	std	%r3, FRAME_SRR0(%r1)
	mfsrr1	%r3
	std	%r3, FRAME_SRR1(%r1)
	mflr	%r3
	std	%r3, FRAME_LR(%r1)
	mfxer	%r3
	std	%r3, FRAME_XER(%r1)
	mfcr	%r3
	std	%r3, FRAME_CR(%r1)
	mfmsr	%r3
	std	%r3, FRAME_MSR(%r1)
	mr	%r3, %r1
	mr	%r31, %r1
	ld	%r2, FRAME_TOC(%r3)
	ld	%r1, FRAME_STACK(%r3)
	bl	exception
	nop
	mr	%r1, %r31
	ld	%r3, FRAME_SRR0(%r1)
	mtsrr0	%r3
	ld	%r3, FRAME_SRR1(%r1)
	mtsrr1	%r3
	ld	%r3, FRAME_LR(%r1)
	mtlr	%r3
	ld	%r3, FRAME_CTR(%r1)
	mtctr	%r3
	ld	%r3, FRAME_XER(%r1)
	mtxer	%r3
	ld	%r3, FRAME_CR(%r1)
	mtcr	%r3
	ld	%r0, 0(%r1)
	.irp	n, 2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
	ld	%r\n, \n*8(%r1)
	.endr
	ld	%r1, 1*8(%r1)
	rfid
	.size	exception_common, . - exception_common

	.bss
	.balign	16
	.globl	stack_top, exception_stack_top
stack:
	.space	0x4000
stack_top:
	.space	0x4000
exception_stack_top:
	.balign	8
opal_base:
	.space	8
opal_entry:
	.space	8
