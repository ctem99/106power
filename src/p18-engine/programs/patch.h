/* What the programs share that write code: memory for it, a first piece of code, and a line for each result. */
#include "start.h"

enum { call_mmap = 9 };                               /* asm/unistd_64.h */
enum { can_read = 1, can_write = 2, can_run = 4, all = 7, is_shared = 1, is_private = 2, is_fixed = 0x10, is_anonymous = 0x20 };
enum { page = 4096 };

typedef int function(void);

static int failed;

__attribute__((unused)) static void result(const char *what, long got, long wanted)
{
    say(what);
    say(": ");
    say_number((u64)got, 10);
    say(got == wanted ? "\n" : ", which is wrong\n");
    failed += got != wanted;
}

static u8 *memory(u64 size, int rights)
{
    return (u8 *)linux_call_6(call_mmap, 0, (long)size, rights, is_private | is_anonymous, -1, 0);
}

__attribute__((unused)) static void copy(volatile u8 *to, const u8 *from, u64 size)
{
    while (size--)
        *to++ = *from++;
}

/* mov eax, n; ret. The number begins at the second byte. */
static const u8 gives_number[] = {0xB8, 7, 0, 0, 0, 0xC3};
