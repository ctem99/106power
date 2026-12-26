/* Code that the program writes, runs, changes and runs again: by a store, by a store that lies in the changed code itself, by
 * repeated and by wide stores, by taking the memory away and giving it back; and changes of the program's own functions, while
 * they run too. elsewhere.c has the ways that do not come from a store to the code's address.
 * The exit status is the number of results that are not what they should be. */
#include "patch.h"

enum { call_mprotect = 10, call_munmap = 11, call_mremap = 25 };      /* asm/unistd_64.h */

static void by_stores(void)
{
    u8 *code = memory(page, all);
    copy(code, gives_number, sizeof gives_number);
    result("written and run", ((function *)code)(), 7);
    ((volatile u8 *)code)[1] = 9;
    result("one byte changed", ((function *)code)(), 9);
    long sum = 0;
    for (int n = 0; n < 200; n++) {                   /* so often that a translator may give up watching the page */
        ((volatile u8 *)code)[1] = (u8)n;
        sum += ((function *)code)();
    }
    result("changed 200 times", sum, 199 * 200 / 2);
    long same = 0;
    for (int n = 0; n < 200; n++) {                   /* what changes is no code, but lies beside it */
        ((volatile u8 *)code)[100] = (u8)n;
        same += ((function *)code)();
    }
    result("its neighbour changed 200 times", same, 199 * 200);
}

enum { after_16_bytes = 1230 + 2 * 0x0003E8B8 };

/* Each piece changes the instruction right behind the store, with no jump between. */
extern const u8 next_byte[], next_string[], next_wide[], next_call[], next_loop[], pieces_end[];
__asm__(
    ".section .rodata\n"
    "next_byte:   movb $42, 1f+1(%rip)\n1: movl $1, %eax\n ret\n"
    "next_string: leaq 1f+1(%rip), %rdi\n movl $4, %ecx\n movb $42, %al\n rep stosb\n1: movl $1, %eax\n ret\n"
    /* 16 bytes; and a register, twice the first 4 of them, that has to be what it was */
#define STORES_16_BYTES \
    "movdqu 2f(%rip), %xmm3\n movdqa %xmm3, %xmm5\n paddd %xmm5, %xmm5\n movdqu %xmm3, 1f(%rip)\n" \
    "1:           movl $1, %eax\n movl $2, %eax\n movl $3, %eax\n nop\n movd %xmm5, %ecx\n addl %ecx, %eax\n ret\n" \
    "2:           movl $1000, %eax\n addl $200, %eax\n addl $30, %eax\n nop\n nop\n nop\n"
    "next_wide:   " STORES_16_BYTES
    "next_call:   call 2f\n1: movl $1, %eax\n ret\n2: movb $55, 1b+1(%rip)\n ret\n"
    /* its own first instruction, 100 times */
    "next_loop:   xorl %ecx, %ecx\n xorl %edx, %edx\n1: movl $0, %eax\n addl %eax, %edx\n incl %ecx\n movb %cl, 1b+1(%rip)\n"
    "             cmpl $100, %ecx\n jne 1b\n movl %edx, %eax\n ret\n"
    "pieces_end:\n .text\n");

static void by_itself(int often)
{
    static const struct {
        const char *what;
        const u8 *from, *end;
        long wanted;
    } pieces[] = {
        {"the next instruction", next_byte, next_string, 42},
        {"by a repeated store", next_string, next_wide, 0x2A2A2A2A},
        {"by a store of 16 bytes", next_wide, next_call, after_16_bytes},
        {"behind a call that has not returned", next_call, next_loop, 55},
        {"in a loop", next_loop, pieces_end, 99 * 100 / 2},
    };
    u8 *code = memory(4 * page, all);
    for (u32 k = 0; k < sizeof pieces / sizeof *pieces; k++) {
        long right = 0;
        for (int n = 0; n < often; n++) {             /* every third time on one page, else across two */
            u8 *at = code + 512 * k + n % 3 * page + (n % 3 && !k ? -8 : 0);
            copy(at, pieces[k].from, (u64)(pieces[k].end - pieces[k].from));
            right += ((function *)at)() == pieces[k].wanted;
        }
        result(pieces[k].what, right, often);
    }
}

static void by_its_place(void)
{
    u8 *code = memory(2 * page, can_read | can_write);
    long sum = 0;
    for (int n = 0; n < 50; n++) {                    /* never to be written and run at the same time */
        linux_call(call_mprotect, (long)code, page, can_read | can_write);
        copy(code, gives_number, sizeof gives_number);
        ((volatile u8 *)code)[1] = (u8)(n / 10);
        linux_call(call_mprotect, (long)code, page, can_read | can_run);
        sum += ((function *)code)();
    }
    result("writable and runnable by turns", sum, 100);
    linux_call(call_munmap, (long)(code + page), page, 0);
    u8 *moved = (u8 *)linux_call_6(call_mremap, (long)code, page, page, 3, (long)(code + page), 0);
    result("moved", moved == code + page ? ((function *)moved)() : -1, 4);
    code = (u8 *)linux_call_6(call_mmap, (long)moved, page, all, is_private | is_anonymous | is_fixed, -1, 0);
    copy(code, gives_number, sizeof gives_number);
    result("new memory at its place", ((function *)code)(), 7);
}

/* The program's own functions, each kind on pages of its own. Their first instruction is as in gives_number, or adds a number. */
int own(void), own_too(void), waits(void (*)(void)), writable(void), writable_self(void), writable_wide(void);
extern u8 own_later[], waits_on[];
__asm__(
    ".balign 4096\nown: movl $11, %eax\n ret\nown_too: movl $12, %eax\n jmp own_later\n"
    ".balign 4096\nown_later: addl $1000, %eax\n ret\n"
    ".balign 4096\nwaits: subq $8, %rsp\n call *%rdi\nwaits_on: movl $13, %eax\n addq $8, %rsp\n ret\n"
    ".balign 4096\n"
    ".section .writable, \"awx\"\n .balign 4096\n"
    "writable: movl $14, %eax\n ret\n"
    ".balign 4096\nwritable_self: movb $99, 1f+1(%rip)\n1: movl $15, %eax\n ret\n"
    ".balign 4096\nwritable_wide: " STORES_16_BYTES ".balign 4096\n"      /* the program's data lie behind, on another page */
    ".text\n");

static void nothing(void) {}
static void change_waits(void) { ((volatile u8 *)waits_on)[1] = 113; }

static void its_own(void)
{
    result("its own", own(), 11);
    result("over two pages", own_too(), 1012);
    result("one that waits", waits(nothing), 13);
    linux_call(call_mprotect, (long)own, 3 * page, all);
    ((volatile u8 *)own_later)[1]++;
    result("the second page changed", own_too(), 1013);
    ((volatile u8 *)own)[1] = 111;
    result("its own changed", own(), 111);
    result("on the same page", own_too(), 1013);
    result("changed while it waits", waits(change_waits), 113);
    result("in a segment to be written and run", writable(), 14);
    ((volatile u8 *)writable)[1] = 114;
    result("changed", writable(), 114);
    result("by itself", writable_self(), 99);
    result("by itself, 16 bytes", writable_wide(), after_16_bytes);
}

int program(const u64 *stack)
{
    (void)stack;
    by_stores();
    by_itself(3);
    by_itself(99);
    by_its_place();
    its_own();
    return failed;
}
