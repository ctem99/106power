/* Writes what Linux gives a program at its start: the arguments, the environment, the auxiliary vector, and the control
 * registers of floating point. The exit status is the number of arguments. */
#include "start.h"

extern const u8 __ehdr_start[];                       /* the linker's: where the file begins in memory */
extern void _start(void);

static void line(const char *name, u64 value)
{
    say(name);
    say(" ");
    say_number(value, 16);
    say("\n");
}

int program(const u64 *stack)
{
    u64 count = *stack;
    char *const *argument = (char *const *)(stack + 1), *const *variable = argument + count + 1;
    line("stack past a multiple of 16:", (u64)stack % 16);
    say_number(count, 10);
    say(" arguments\n");
    for (u64 k = 0; k < count; k++) {
        say_number(k, 10);
        say(": ");
        say(argument[k]);
        say("\n");
    }
    line("after the last:", (u64)argument[count]);
    for (; *variable; variable++) {
        say("variable ");
        say(*variable);
        say("\n");
    }

    u64 value[64] = {0}, given = 0;
    for (const u64 *pair = (const u64 *)(variable + 1); pair[0]; pair += 2)
        if (pair[0] < 64) {
            value[pair[0]] = pair[1];
            given |= 1ul << pair[0];
        }
    /* linux/auxvec.h */
    line("program headers, from the file's start:", value[3] - (u64)__ehdr_start);
    line("size of one:", value[4]);
    line("how many:", value[5]);
    line("type of the first:", *(const u32 *)value[3]);
    line("page:", value[6]);
    line("base:", value[7]);
    line("flags:", value[8]);
    line("entry, from _start:", value[9] - (u64)_start);
    line("user:", value[11]);
    line("group:", value[13]);
    line("clock ticks:", value[17]);
    line("secure:", value[23]);
    line("random bytes there:", given >> 25 & 1 && value[25] != 0);
    say("platform: ");
    say((const char *)value[15]);
    say("\nfile: ");
    say((const char *)value[31]);
    say("\n");

    u32 mxcsr;
    unsigned short control;
    __asm__("stmxcsr %0\n\tfnstcw %1" : "=m"(mxcsr), "=m"(control));
    line("MXCSR:", mxcsr);
    line("x87 control:", control);
    return (int)count;
}
