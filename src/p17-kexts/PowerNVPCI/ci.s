; PowerNVPCI: cache-inhibited access to a 64-bit real address.
;
; UInt32 powernv_ci_read(UInt32 high, UInt32 low, int size)
; void powernv_ci_write(UInt32 high, UInt32 low, UInt32 dataHigh, UInt32 data, int size)
;
; lbzcix, lhzcix, lwzcix, stbcix, sthcix, stwcix and stdcix take a real address in hypervisor state with MSR[DR] = 0
; (Power ISA 2.07B, Book III-S 4.4.1). MSR[DR] and MSR[EE] go off and MSR[SF] on around the one access; MSR[IR] stays on,
; as xnu does in ml_set_physical_disabled (osfmk/ppc/machine_routines_asm.s line 73), so the code runs where it is loaded.
; The instructions are written as words, 31 << 26 | RS << 21 | RB << 11 | XO << 1, which Apple's assembler does not know.
	.text
	.align	5
	.globl	_powernv_ci_read
_powernv_ci_read:
	mfmsr	r8
	li	r0,0x10			; MSR[DR]
	ori	r0,r0,0x8000		; MSR[EE]
	andc	r9,r8,r0
	li	r0,1
	rldicr	r0,r0,63,0		; MSR[SF]
	or	r9,r9,r0
	cmpwi	cr0,r5,2
	mtmsrd	r9
	isync
	rldicl	r4,r4,0,32
	rldimi	r4,r3,32,0		; high:low
	sync
	beq	L2
	bgt	L4
	.long	0x7c600000 | (4 << 11) | (853 << 1)	; lbzcix r3,0,r4
	b	Lrdone
L2:	.long	0x7c600000 | (4 << 11) | (821 << 1)	; lhzcix
	b	Lrdone
L4:	.long	0x7c600000 | (4 << 11) | (789 << 1)	; lwzcix
Lrdone:	sync
	mtmsrd	r8
	isync
	blr

	.align	5
	.globl	_powernv_ci_write
_powernv_ci_write:
	mfmsr	r8
	li	r0,0x10
	ori	r0,r0,0x8000
	andc	r9,r8,r0
	li	r0,1
	rldicr	r0,r0,63,0
	or	r9,r9,r0
	cmpwi	cr0,r7,4
	cmpwi	cr1,r7,2
	mtmsrd	r9
	isync
	rldicl	r4,r4,0,32
	rldimi	r4,r3,32,0
	rldicl	r6,r6,0,32
	rldimi	r6,r5,32,0
	sync
	beq	L14
	bgt	L18
	beq	cr1,L12
	.long	0x7cc00000 | (4 << 11) | (981 << 1)	; stbcix r6,0,r4
	b	Lwdone
L12:	.long	0x7cc00000 | (4 << 11) | (949 << 1)	; sthcix
	b	Lwdone
L14:	.long	0x7cc00000 | (4 << 11) | (917 << 1)	; stwcix
	b	Lwdone
L18:	.long	0x7cc00000 | (4 << 11) | (1013 << 1)	; stdcix
Lwdone:	sync
	mtmsrd	r8
	isync
	blr
