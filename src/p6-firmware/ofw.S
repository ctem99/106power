/*
 * P6 firmware layer: OpenBIOS for PowerNV inside the 64-bit image.
 *
 * ofw.bin is build/openbios-mini/out/openbios-powernv.elf's one load segment (ELF32 big-endian, linked
 * at 0x20800000 by its arch/ppc/powernv/ldscript), copied out by objcopy -O binary: the file's bytes
 * only, as OpenBIOS clears its own .bss (start.S, start_master). ld.script places this section at
 * OFW_BASE, the segment's address (ofw.ld, written by the Makefile), so the bytes run where they are
 * linked. The Makefile defines OFW_BIN.
 */
	.section ".ofw", "ax"
	.globl	p6_ofw_image
p6_ofw_image:
	.incbin	OFW_BIN
	.globl	p6_ofw_image_end
p6_ofw_image_end:
