/*
 * P6 firmware layer (src/p13-payload/p32.ld): the 32-bit part, linked at P32_BASE (p32-base.ld), where ld.script places its bytes in
 * the 64-bit image. Its entry, _start32, is the first byte, which is where main.c enters it (p6_enter32). The
 * zero-initialised data and the stack are kept inside .data, so objcopy -O binary writes them as zeros
 * and nothing past the image needs clearing.
 */
OUTPUT_FORMAT("elf32-powerpc")
OUTPUT_ARCH(powerpc:common)
ENTRY(_start32)
INCLUDE p32-base.ld

SECTIONS
{
	. = P32_BASE;
	.text : {
		KEEP(*(.text.entry32))
		*(.text .text.*)
		*(.glink)
	}
	.rodata : { *(.rodata .rodata.*) *(.sdata2 .sdata2.*) }
	.data : ALIGN(16) {
		*(.data .data.*)
		*(.sdata .sdata.*)
		*(.branch_lt) *(.iplt)
		*(.bss .bss.* .sbss .sbss.* COMMON)
		. = ALIGN(16);
		p32_stack_bottom = .;
		. += 0x4000;
		p32_stack_top = .;
		LONG(0)		/* a data word: the section stays PROGBITS */
	}
	/* the linker makes this one for ifuncs; the part has none, so it must stay empty */
	.rela.iplt : { *(.rela.iplt) }
	/DISCARD/ : { *(.eh_frame) *(.comment) *(.note .note.*) *(.gnu.attributes) }
}
ASSERT(SIZEOF(.rela.iplt) == 0, "the 32-bit part has relocations to apply")
ASSERT(_start32 == P32_BASE, "_start32 must be the first byte of the 32-bit part")
