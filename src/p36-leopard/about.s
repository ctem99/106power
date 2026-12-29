/* The code src/p36-leopard/levels.sh puts into loginwindow of Mac OS X 10.5.8 for About This System: its bytes stand there in hex. They take
 * the place of the part, 0x409b8 to 0x40aef of the ppc slice, that brings a processor's speed to one Apple sold.
 *   start     the speed: r9 has it in MHz, r30 takes it with 0 for its last digit, so that two decimals are cut and not rounded, as IBM
 *             does (2.328 GHz is "8-core 2.32 GHz POWER8 processor")
 *   cores     called in place of CFStringCreateWithFormat for the line of speed and name: r8, the third value of the format, is the
 *             cores of one CPU; with one core the format is Mac OS X's own, without a number of cores: 1 GHz POWER8
 *   threads   called in place of objc_msgSend for the line of the L3 cache: r7, the second value of the format, is the threads of one core,
 *             and r8, the third, the ending of the word: "s", or nothing for one thread
 * The addresses are those of functions and data in the slice: sysctlbyname's stub 0x46e38, CFStringCreateWithFormat's 0x454a8, "hw.packages"
 * 0x5c534, 0x47bda the last letter of a text that ends in s, 0x40e14 the caller's own in r31; objc_msgSend is at 0xfffeff00 in every program.
 * To bytes: powerpc64-linux-gnu-as -a32 -mppc about.s, then objcopy -O binary -j .text */
	.machine ppc
	.set at, 0x409b8
	.macro go op, to
9:	\op . + (\to - (at + (9b - start)))
	.endm
start:	li 0,10
	divwu 30,9,0
	mulli 30,30,10
	go b, 0x40af0
	/* ratio: r3 by r4, names of sysctlbyname the kernel has */
ratio:	mflr 0
	stw 0,8(1)
	stwu 1,-80(1)
	stw 4,56(1)
	li 6,0
	li 7,0
	stw 6,60(1)
	stw 6,64(1)
	li 0,4
	stw 0,68(1)
	addi 4,1,60
	addi 5,1,68
	go bl, 0x46e38
	lwz 3,56(1)
	addi 4,1,64
	addi 5,1,68
	li 6,0
	li 7,0
	go bl, 0x46e38
	lwz 3,60(1)
	lwz 9,64(1)
	cmpwi 7,9,1
	blt 7,1f
	divwu 3,3,9
1:	addi 1,1,80
	lwz 0,8(1)
	mtlr 0
	blr
	/* cores: for CFStringCreateWithFormat, r8 = cores of a CPU; with one, r5 = Mac OS X's own "%1$@ %2$@" */
cores:	mflr 0
	stw 0,8(1)
	stwu 1,-192(1)
	stmw 3,56(1)
	addi 3,31,(at + (phys - start)) - 0x40e14
	addis 4,31,2
	addi 4,4,(0x5c534 - 0x40e14) - 0x20000
	bl ratio
	stw 3,76(1)
	cmpwi 7,3,1
	bne 7,2f
	addis 5,31,2
	addi 5,5,-2784
	stw 5,64(1)
2:
	lmw 3,56(1)
	addi 1,1,192
	lwz 0,8(1)
	mtlr 0
	go b, 0x454a8
	/* threads: for objc_msgSend, r7 = threads of a core, r8 = the "s" in memory, or the 0 behind it when r7 is 1 */
threads: mflr 0
	stw 0,8(1)
	stwu 1,-192(1)
	stmw 3,56(1)
	bcl 20,31,3f
3:	mflr 9
	addi 3,9,logic - 3b
	addi 4,9,phys - 3b
	bl ratio
4:	stw 3,72(1)
	mflr 9
	addi 9,9,0x47bda - (at + (4b - start))
	subfic 0,3,1
	addze 9,9
	stw 9,76(1)
	lmw 3,56(1)
	addi 1,1,192
	lwz 0,8(1)
	mtlr 0
	ba 0xfffeff00
phys:	.asciz "hw.physicalcpu_max"
logic:	.asciz "hw.ncpu"
end:
