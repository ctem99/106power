/*
 * P6 firmware layer: OPAL calls from 32-bit mode, src/p13-payload/opal32.S with p32_opal_call64 added.
 *
 * OPAL is entered "64bit HV real mode", big-endian (R/tools/ibmpower/skiboot-derived/772e6168cf8a/
 * doc/opal-spec.rst lines 162-169), and opal_entry does not switch to 64-bit mode itself: in a
 * big-endian skiboot it starts with OPAL_ENTRY_TO_SKIBOOT_ENDIAN, which is empty there
 * (R/tools/ibmpower/skiboot/asm/head.S lines 935-937, include/asm-utils.h lines 51-55), and in a
 * little-endian one that macro flips MSR[LE] only (asm-utils.h lines 33-43). In 32-bit mode the high
 * 32 bits of every effective address count as zero (PowerISA_V2.07B.pdf, Book III-S 5.7.1, page 891),
 * so OPAL could not reach its own addresses above 4 GiB. A 32-bit caller therefore sets MSR[SF] with
 * mtmsrd (L=0 places RS bit 0 into MSR[SF] and leaves HV, ME and LE alone; it is context
 * synchronizing: PowerISA_V2.07B.pdf, Book III-S page 887), calls opal_entry, and puts its own MSR
 * back the same way after the return. The token and the arguments go in with their high halves
 * cleared, as the 32-bit ABI leaves those undefined; r2 (the 32-bit ABI's reserved register) and CR
 * are saved around the call; OPAL keeps r1 and r13-r31 (opal-spec.rst lines 162-165), so the saved
 * MSR waits in r31 and the stack is touched only in 32-bit mode.
 *
 * int32_t p32_opal_call(uint32_t token, uint32_t a0, uint32_t a1, uint32_t a2)
 * returns the low word of OPAL's 64-bit return value (OPAL's return codes fit in it).
 *
 * int32_t p32_opal_call64(const uint64_t args[7], uint32_t token)
 * is the same call with seven whole 64-bit arguments from memory, OpenBIOS's opal_call hook (payload.h).
 */
#define FRAME	32	/* 0 back chain, 8 CR, 12 r2, 16 r31; LR goes to FRAME+4, the caller's slot */

	.section ".text"
	.align	2
	.globl	p32_opal_call
	.type	p32_opal_call, @function
p32_opal_call:
	stwu	%r1, -FRAME(%r1)
	mflr	%r0
	stw	%r0, FRAME+4(%r1)
	mfcr	%r0
	stw	%r0, 8(%r1)
	stw	%r2, 12(%r1)
	stw	%r31, 16(%r1)

	clrldi	%r0, %r3, 32		/* token */
	clrldi	%r3, %r4, 32
	clrldi	%r4, %r5, 32
	clrldi	%r5, %r6, 32
.Lcall:
	lis	%r12, p32_opal_entry@ha
	addi	%r12, %r12, p32_opal_entry@l
	ld	%r12, 0(%r12)
	mtctr	%r12
	lis	%r12, p32_opal_base@ha
	addi	%r12, %r12, p32_opal_base@l
	ld	%r2, 0(%r12)

	mfmsr	%r31			/* this mode's MSR, SF clear */
	li	%r12, 1
	rldicr	%r12, %r12, 63, 0	/* MSR_SF */
	or	%r12, %r31, %r12
	mtmsrd	%r12			/* 64-bit mode */
	isync
	bctrl
	mtmsrd	%r31			/* back to 32-bit mode */
	isync

	lwz	%r31, 16(%r1)
	lwz	%r2, 12(%r1)
	lwz	%r0, 8(%r1)
	mtcrf	0xff, %r0
	lwz	%r0, FRAME+4(%r1)
	mtlr	%r0
	addi	%r1, %r1, FRAME
	blr
	.size	p32_opal_call, . - p32_opal_call

	.globl	p32_opal_call64
	.type	p32_opal_call64, @function
p32_opal_call64:
	stwu	%r1, -FRAME(%r1)
	mflr	%r0
	stw	%r0, FRAME+4(%r1)
	mfcr	%r0
	stw	%r0, 8(%r1)
	stw	%r2, 12(%r1)
	stw	%r31, 16(%r1)

	clrldi	%r0, %r4, 32		/* token */
	mr	%r11, %r3
	ld	%r3, 0(%r11)
	ld	%r4, 8(%r11)
	ld	%r5, 16(%r11)
	ld	%r6, 24(%r11)
	ld	%r7, 32(%r11)
	ld	%r8, 40(%r11)
	ld	%r9, 48(%r11)
	b	.Lcall
	.size	p32_opal_call64, . - p32_opal_call64
