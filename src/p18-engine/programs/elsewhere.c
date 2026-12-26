/* Code that changes without a store to its address: written at another address of the same memory, into the file it is mapped
 * from, or by a system call. A processor runs what is in memory once an instruction like cpuid stands between; qemu-x86_64
 * 11.1.4 runs the old code for the first two, and gives EFAULT for a call that writes into two pages with code. So the numbers
 * that are right are here. The exit status is the number of results that are not. */
#include "patch.h"

enum { call_read = 0, call_pwrite64 = 18, call_pipe = 22, call_madvise = 28, call_ftruncate = 77, call_memfd_create = 319 };

/* What the processor asks of a program before it runs what was written at another address: cpuid lets nothing pass. */
static void in_order(void)
{
    u32 a = 0, b, c = 0, d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d) : : "memory");
}

/* The same memory at two addresses, one to write and one to run. */
static void by_another_address(void)
{
    const int file = (int)linux_call(call_memfd_create, (long)"code", 0, 0);
    linux_call(call_ftruncate, file, page, 0);
    volatile u8 *write = (u8 *)linux_call_6(call_mmap, 0, page, can_read | can_write, is_shared, file, 0);
    u8 *run = (u8 *)linux_call_6(call_mmap, 0, page, can_read | can_run, is_shared, file, 0);
    copy(write, gives_number, sizeof gives_number);
    in_order();
    result("written elsewhere", ((function *)run)(), 7);
    long sum = 0;
    for (int n = 0; n < 100; n++) {
        write[1] = (u8)n;
        in_order();
        sum += ((function *)run)();
    }
    result("changed elsewhere 100 times", sum, 99 * 100 / 2);
    static const u8 other[] = {0xB8, 0x34, 0x12, 0, 0, 0xC3};
    linux_call_6(call_pwrite64, file, (long)other, sizeof other, 0, 0, 0);
    result("written into its file", ((function *)run)(), 0x1234);
}

static void by_the_system(void)
{
    u8 *code = memory(2 * page, all);
    int ends[2];
    linux_call(call_pipe, (long)ends, 0, 0);
    copy(code, gives_number, sizeof gives_number);
    copy(code + page - 2, gives_number, sizeof gives_number);
    long before = ((function *)code)() + ((function *)(code + page - 2))();
    static const u8 text[] = {0xB8, 21, 0, 0, 0, 0xC3};
    linux_call(call_write, ends[1], (long)text, sizeof text);
    long count = linux_call(call_read, ends[0], (long)code, 100);
    result("read into it", count * 100 + ((function *)code)(), 621);
    linux_call(call_write, ends[1], (long)text, sizeof text);
    count = linux_call(call_read, ends[0], (long)(code + page - 2), 100);
    result("read across two pages", before * 10000 + count * 100 + ((function *)(code + page - 2))(), 140621);
    linux_call(call_madvise, (long)code, page, 4);    /* MADV_DONTNEED: all 0 again */
    copy(code + 1, gives_number, sizeof gives_number);
    ((volatile u8 *)code)[0] = 0x90;                  /* nop */
    result("emptied and written again", ((function *)code)(), 7);
}

int program(const u64 *stack)
{
    (void)stack;
    by_another_address();
    by_the_system();
    return failed;
}
