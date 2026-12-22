/* The little that atomrun needs of a system: read a file, write a file, a line on the error output, an end.
 * On the Mac it is the C library; on ppc64 Linux, for which there is none here, system calls and a start of its own. */
#include "os.h"

#ifdef __linux__
#ifndef __powerpc64__
#error "only ppc64 Linux"
#endif
static long call3(long n, long a, long b, long c)
{
	register long r0 __asm__("r0") = n, r3 __asm__("r3") = a, r4 __asm__("r4") = b, r5 __asm__("r5") = c;
	__asm__ volatile("sc; bns+ 1f; li 3,-1; 1:" : "+r"(r0), "+r"(r3), "+r"(r4), "+r"(r5) : :
		"r6", "r7", "r8", "r9", "r10", "r11", "r12", "cr0", "ctr", "memory");
	return r3;
}
#define read(f, b, n) call3(3, f, (long)(b), n)
#define write(f, b, n) call3(4, f, (long)(b), n)
#define open(p, f, m) call3(5, (long)(p), f, m)
#define _exit(c) call3(1, c, 0, 0)
#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT 0100
#define O_TRUNC 01000

void *memset(void *d, int c, size_t n)
{
	volatile unsigned char *p = d;
	while (n--) *p++ = c;
	return d;
}
void *memcpy(void *d, const void *s, size_t n)
{
	volatile unsigned char *p = d;
	const unsigned char *q = s;
	while (n--) *p++ = *q++;
	return d;
}
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strncmp(const char *a, const char *b, size_t n)
{
	for (; n; n--, a++, b++)
		if (*a != *b || !*a) return (unsigned char)*a - (unsigned char)*b;
	return 0;
}
int strcmp(const char *a, const char *b) { return strncmp(a, b, (size_t)-1); }

/* ELFv1: _start is a descriptor; the stack pointer at entry points at argc, then argv */
int main(int, char **);
__attribute__((used)) static void begin(long *sp) { os_exit(main((int)sp[0], (char **)(sp + 1))); }
__asm__(".section .opd,\"aw\"\n.align 3\n.globl _start\n_start: .quad .L._start,.TOC.@tocbase,0\n.previous\n"
	".text\n.L._start: mr 3,1\nclrrdi 1,1,4\nli 0,0\nstdu 0,-128(1)\nbl begin\nnop\n");
#else
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#endif

static char pool[64 << 20] __attribute__((aligned(16)));
static size_t used;
void *zalloc(size_t n)
{
	void *p = pool + used;
	used += (n + 15) & ~(size_t)15;
	if (used > sizeof(pool)) { os_error("atomrun: memory used up\n", 24); os_exit(2); }
	return p;
}

void os_exit(int c) { _exit(c); for (;;) ; }
void os_error(const char *s, size_t n) { if (write(2, s, n) < 0) _exit(2); }

char *os_read(const char *path, size_t *size)
{
	enum { MOST = 1 << 20 };
	long f = open(path, O_RDONLY, 0), n;
	char *b;
	if (f < 0) return NULL;
	b = zalloc(MOST + 1);
	*size = 0;
	while ((n = read(f, b + *size, MOST - *size)) > 0) *size += n;
	return n < 0 || *size == MOST ? NULL : b;
}
int os_create(const char *path) { return (int)open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644); }
void os_write(int f, const char *b, size_t n)
{
	while (n) {
		long d = write(f, b, n);
		if (d <= 0) { os_error("atomrun: write failed\n", 22); os_exit(2); }
		b += d; n -= d;
	}
}
