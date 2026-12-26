/* Jumps to code that nothing in the program names: its address is made of a number that is stored with its bits changed, so that
 * a translator that reads the program finds neither the code nor a way to it. One piece begins in the middle of an instruction
 * of another. The exit status is the number of results that are not what they should be. */
#include "start.h"

typedef u64 function(u64);

/* Behind a function that returns, in a section with code. */
extern const u8 before_them[];
__asm__(
    ".text\n.balign 16\nbefore_them: ret\n"
    "first:  movl $1, %eax\n addq %rdi, %rax\n ret\n"
    "second: movl $3, %eax\n1: imulq %rdi, %rax\n decq %rdi\n cmpq $1, %rdi\n ja 1b\n ret\n"
    /* from its third byte on: 48 89 F8, mov rax, rdi; 0F AF C7, imul eax, edi; C3, ret */
    "third:  movabsq $0x90C3C7AF0FF88948, %rax\n movq %rdi, %rax\n ret\n"
    "fourth: movq %rdi, %rax\n testq %rdi, %rdi\n je 1f\n pushq %rdi\n decq %rdi\n call fourth\n popq %rdi\n addq %rdi, %rax\n1: ret\n"
    ".section .rodata\n.balign 4\n"
    "places: .long (first - before_them) ^ 0x5A5A5A5A, (second - before_them) ^ 0x5A5A5A5A\n"
    "        .long (third - before_them) ^ 0x5A5A5A5A, (fourth - before_them) ^ 0x5A5A5A5A\n.text\n");
extern const u32 places[];

__attribute__((noinline)) static function *found(u32 which, u32 key, u32 more)
{
    return (function *)(before_them + (places[which] ^ key) + more);
}

static int failed;

static void result(const char *what, u64 got, u64 wanted)
{
    say(what);
    say(": ");
    say_number(got, 10);
    say(got == wanted ? "\n" : ", which is wrong\n");
    failed += got != wanted;
}

int program(const u64 *stack)
{
    const u32 key = (u32)*stack * 0x5A5A5A5A;         /* the count of the arguments is 1 */
    result("a sum", found(0, key, 0)(41), 42);
    result("a loop", found(1, key, 0)(10), 3 * 3628800);
    result("the middle of an instruction", found(2, key, 2)(12), 144);
    result("the whole instruction", found(2, key, 0)(12), 12);
    result("a recursion", found(3, key, 0)(1000), 500500);
    return failed;
}
