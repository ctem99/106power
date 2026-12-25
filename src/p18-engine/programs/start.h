/* What the programs of this directory share. They are x86-64 Linux programs without a C library, to be run through the
 * translation engine and by an x86-64 processor (or qemu-x86_64), with the same output and exit status.
 *   x86_64-linux-gnu-gcc -O2 -ffreestanding -fno-stack-protector -fno-pie -no-pie -nostdlib -static -o NAME NAME.c */
typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long u64;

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

__asm__(".globl _start\n_start:\n\txorl %ebp, %ebp\n\tmovq %rsp, %rdi\n\tandq $-16, %rsp\n\tcall start\n\thlt\n");
