/* What the programs of this directory share. They are x86-64 Linux programs without a C library, to be run through the
 * translation engine and by an x86-64 processor (or qemu-x86_64), with the same output and exit status.
 *   x86_64-linux-gnu-gcc -O2 -ffreestanding -fno-stack-protector -fno-pie -no-pie -nostdlib -static -o NAME NAME.c
 * Those without x86's own instructions are arm64 Linux programs too; -mgeneral-regs-only leaves them whole numbers alone.
 *   aarch64-linux-gnu-gcc -O2 -mgeneral-regs-only (the same options) -o NAME NAME.c */
typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long u64;

#ifdef __aarch64__
enum { call_write = 64, call_exit = 93, call_exit_group = 94 };      /* asm-generic/unistd.h */

static inline long linux_call_6(long number, long a, long b, long c, long d, long e, long f)
{
    register long x8 __asm__("x8") = number, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c, x3 __asm__("x3") = d,
                  x4 __asm__("x4") = e, x5 __asm__("x5") = f;
    __asm__ volatile("svc 0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
    return x0;
}

static inline long linux_call(long number, long a, long b, long c) { return linux_call_6(number, a, b, c, 0, 0, 0); }

/* gcc calls it for more than a few bytes */
__attribute__((used, optimize("no-tree-loop-distribute-patterns"))) void *memset(void *to, int value, unsigned long count)
{
    u8 *t = to;
    while (count--)
        *t++ = (u8)value;
    return to;
}
#else
enum { call_write = 1, call_exit = 60, call_exit_group = 231 };      /* asm/unistd_64.h */

static inline long linux_call(long number, long a, long b, long c)
{
    long result;
    __asm__ volatile("syscall" : "=a"(result) : "0"(number), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory");
    return result;
}

static inline long linux_call_6(long number, long a, long b, long c, long d, long e, long f)
{
    register long r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
    long result;
    __asm__ volatile("syscall" : "=a"(result) : "0"(number), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9) : "rcx", "r11", "memory");
    return result;
}
#endif

/* Text is gathered and written in pieces: a piece is full, or the program ends. */
static char text[256];
static u64 used;

static void flush(void)
{
    u64 done = 0;
    while (done < used) {
        long n = linux_call(call_write, 1, (long)(text + done), (long)(used - done));
        if (n <= 0)
            linux_call(call_exit_group, 99, 0, 0);
        done += (u64)n;
    }
    used = 0;
}

static void put(char c)
{
    if (used == sizeof text)
        flush();
    text[used++] = c;
}

static void say(const char *s)
{
    while (*s)
        put(*s++);
}

static void say_number(u64 n, u32 base)
{
    char digits[20];
    u32 count = 0;
    do
        digits[count++] = "0123456789abcdef"[n % base];
    while (n /= base);
    while (count)
        put(digits[--count]);
}

/* the stack as Linux gives it: the count, the arguments, 0, the environment, 0, the auxiliary vector */
int program(const u64 *stack);

__attribute__((used)) static void start(const u64 *stack)
{
    int status = program(stack);
    flush();
    linux_call(call_exit_group, status, 0, 0);
}

#ifdef __aarch64__
__asm__(".globl _start\n_start:\n\tmov x29, xzr\n\tmov x0, sp\n\tbl start\n\tbrk #0\n");
#else
__asm__(".globl _start\n_start:\n\txorl %ebp, %ebp\n\tmovq %rsp, %rdi\n\tandq $-16, %rsp\n\tcall start\n\thlt\n");
#endif
