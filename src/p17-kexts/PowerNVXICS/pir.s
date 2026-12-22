; PowerNVXICS: UInt32 powernv_pir(void), the hardware thread this runs on: SPR 1023, PIR (Power ISA 2.07B, Book III-S 5.4.4)
	.text
	.align	5
	.globl	_powernv_pir
_powernv_pir:
	mfspr	r3,1023
	blr
