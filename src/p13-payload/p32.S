/*
 * P13 payload: the 32-bit part inside the 64-bit image.
 *
 * p32.bin is the 32-bit part (entry32.S, opal32.S, main32.c, built with -m32 and linked by p32.ld at
 * P32_BASE), copied out of its ELF32 file by objcopy -O binary; ld.script places this section at
 * P32_BASE (p32-base.ld), so the bytes run where they are linked. The Makefile defines P32_BIN.
 */
	.section ".p32", "ax"
	.globl	p13_p32_image
p13_p32_image:
	.incbin	P32_BIN
	.globl	p13_p32_image_end
p13_p32_image_end:
