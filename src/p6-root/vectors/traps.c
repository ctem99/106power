/* traps dcba|mcrxr|illegal|vsx: runs one instruction a POWER8 does not know or a program may not use.
 *   dcba     dcba 0,r1, a hint that does nothing on a processor without it: the kernel steps over it, exits 0
 *   mcrxr    mcrxr cr1, which the kernel does in the processor's place: exits 0 when it did it right. QEMU's POWER8 does it itself
 *   illegal  the word 0, which no processor knows: a signal ends the program (SIGILL)
 *   vsx      xvcpsgndp vs0,vs0,vs0, whose registers the kernel does not save: the same signal
 * Exits 1 when the instruction did not do what it should, 2 on a usage error. */
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
	unsigned cr, xer;

	if (argc != 2)
		return 2;
	if (!strcmp(argv[1], "dcba")) {
		char line[256];

		__asm__ volatile("dcba 0,%0" : : "r" (((unsigned)line + 127) & ~127u) : "memory");
		printf("traps: dcba is stepped over\n");
		return 0;
	}
	if (!strcmp(argv[1], "mcrxr")) {
		/* mcrxr cr1 (31, XO 512): the top four bits of XER go to cr1 and are cleared */
		__asm__ volatile("mtxer %2\n\t.long 0x7c800400\n\tmfcr %0\n\tmfxer %1" : "=r" (cr), "=r" (xer)
		                 : "r" (0xe0000000u) : "cr1", "xer");
		printf("traps: mcrxr gives %x, XER %08x\n", cr >> 24 & 15, xer);
		return !((cr >> 24 & 15) == 14 && !(xer & 0xf0000000u));
	}
	if (!strcmp(argv[1], "illegal"))
		__asm__ volatile(".long 0");
	else if (!strcmp(argv[1], "vsx"))
		__asm__ volatile(".long 0xf0000780" : : : "fr0");
	else
		return 2;
	printf("traps: %s went on\n", argv[1]);
	return 1;
}
