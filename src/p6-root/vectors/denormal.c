/* Denormalized numbers, loaded and used at once. A POWER8 interrupts some of these instructions (fcmpu among them) for the
 * system to put the registers into another form; a system that does not know the interrupt stops at the first of them, so on a
 * new kernel this program runs before any other. It compares and adds numbers whose bits it knows and prints a line for each,
 * "ok" or what it got. Exits 0 when all are right. */
#include <stdio.h>
#include <string.h>

static int wrong;

static void say(const char *what, unsigned long long got, unsigned long long want)
{
	if (got == want)
		printf("denormal: %s ok\n", what);
	else
		printf("denormal: %s gives %llx, not %llx\n", what, got, want), wrong = 1;
	fflush(stdout);
}

/* the four bits fcmpu puts into a field of the CR: less, greater, equal, unordered */
static unsigned compare_single(unsigned a, unsigned b)
{
	unsigned cr;
	__asm__ volatile("lfs f1,0(%1)\n\tlfs f2,0(%2)\n\tfcmpu cr1,f1,f2\n\tmfcr %0" : "=r" (cr)
	                 : "b" (&a), "b" (&b), "m" (a), "m" (b) : "fr1", "fr2", "cr1");
	return cr >> 24 & 15;
}

static unsigned compare_double(unsigned long long a, unsigned long long b)
{
	unsigned cr;
	__asm__ volatile("lfd f1,0(%1)\n\tlfd f2,0(%2)\n\tfcmpu cr1,f1,f2\n\tmfcr %0" : "=r" (cr)
	                 : "b" (&a), "b" (&b), "m" (a), "m" (b) : "fr1", "fr2", "cr1");
	return cr >> 24 & 15;
}

static unsigned add_single(unsigned a, unsigned b)
{
	unsigned sum;
	__asm__ volatile("lfs f1,0(%1)\n\tlfs f2,0(%2)\n\tfadds f1,f1,f2\n\tstfs f1,0(%3)"
	                 : "=m" (sum) : "b" (&a), "b" (&b), "b" (&sum), "m" (a), "m" (b) : "fr1", "fr2");
	return sum;
}

static unsigned long long add_double(unsigned long long a, unsigned long long b)
{
	unsigned long long sum;
	__asm__ volatile("lfd f1,0(%1)\n\tlfd f2,0(%2)\n\tfadd f1,f1,f2\n\tstfd f1,0(%3)"
	                 : "=m" (sum) : "b" (&a), "b" (&b), "b" (&sum), "m" (a), "m" (b) : "fr1", "fr2");
	return sum;
}

int main(void)
{
	say("fcmpu of two single numbers, less,", compare_single(0x00000001, 0x00000002), 8);
	say("fcmpu of two single numbers, greater,", compare_single(0x007fffff, 0x807fffff), 4);
	say("fcmpu of two single numbers, equal,", compare_single(0x00400000, 0x00400000), 2);
	say("fcmpu of two double numbers", compare_double(0x0000000000000001ULL, 0x000fffffffffffffULL), 8);
	say("fadds", add_single(0x00000001, 0x00000002), 0x00000003);
	say("fadd", add_double(0x0000000000000001ULL, 0x0000000000000002ULL), 0x0000000000000003ULL);
	return wrong;
}
