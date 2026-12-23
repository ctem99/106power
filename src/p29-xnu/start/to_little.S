/*
 * From big-endian to little-endian, going on behind the last instruction here. Big-endian code, in place in
 * little-endian files.
 *
 * rfid sets MSR[LE], bit 63, from SRR1 and takes the next instruction from SRR0 under the new MSR (Power ISA 2.07B
 * Book III-S, "Return From Interrupt Doubleword"); only it, hrfid and an interrupt change MSR[LE]. Interrupts are off
 * where this runs. Changes r11, r12, SRR0 and SRR1; LR is kept.
 */
	.text
	mflr	%r12
	bcl	20, 31, 1f
1:	mflr	%r11
	mtlr	%r12
	addi	%r11, %r11, 2f - 1b
	mtsrr0	%r11
	mfmsr	%r11
	ori	%r11, %r11, 1
	mtsrr1	%r11
	rfid
2:
