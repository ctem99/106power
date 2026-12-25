/* A small compiler that works as those of programming languages do while a program runs: the functions of a bytecode are made into
 * x86 functions when they are called for the first time. Until then a call goes to a piece of code that calls the compiler,
 * which then changes the call itself. All code lies in one memory, each function behind the one before. Each function is also
 * done by an interpreter, and the results have to be the same. The exit status is the number of those that are not. */
#include "patch.h"

/* A machine with a stack and eight variables in each frame, the arguments being the first of them. */
enum { push, load, keep, add, take, times, divide, rest, both, differ, less, equal, jump, if_zero, call, give, print };
typedef struct {
    short what, argument;
    int number;
} step;
enum { variables = 8, functions = 6, most_steps = 40 };

static const step code_of[functions][most_steps] = {
    {   /* 0: Fibonacci's numbers, by two calls */
        {load, 0, 0}, {push, 0, 2}, {less, 0, 0}, {if_zero, 6, 0}, {load, 0, 0}, {give, 0, 0},
        {load, 0, 0}, {push, 0, 1}, {take, 0, 0}, {call, 1, 0}, {load, 0, 0}, {push, 0, 2}, {take, 0, 0}, {call, 1, 0}, {add, 0, 0}, {give, 0, 0}},
    {   /* 1: the greatest number that divides two */
        {load, 1, 0}, {if_zero, 10, 0}, {load, 0, 0}, {load, 1, 0}, {rest, 0, 0}, {load, 1, 0}, {keep, 0, 0}, {keep, 1, 0}, {jump, 0, 0}, {give, 0, 0},
        {load, 0, 0}, {give, 0, 0}},
    {   /* 2: how many steps 3n+1 takes to 1 */
        {push, 0, 0}, {keep, 1, 0},
        {load, 0, 0}, {push, 0, 1}, {equal, 0, 0}, {if_zero, 8, 0}, {load, 1, 0}, {give, 0, 0},
        {load, 1, 0}, {push, 0, 1}, {add, 0, 0}, {keep, 1, 0},
        {load, 0, 0}, {push, 0, 1}, {both, 0, 0}, {if_zero, 23, 0},
        {load, 0, 0}, {push, 0, 3}, {times, 0, 0}, {push, 0, 1}, {add, 0, 0}, {keep, 0, 0}, {jump, 2, 0},
        {load, 0, 0}, {push, 0, 2}, {divide, 0, 0}, {keep, 0, 0}, {jump, 2, 0}},
    {   /* 3: the sum of those steps for all numbers up to one, each printed that is longer than any before */
        {push, 0, 0}, {keep, 1, 0}, {push, 0, 0}, {keep, 2, 0},
        {load, 0, 0}, {if_zero, 24, 0},
        {load, 0, 0}, {call, 1, 2}, {keep, 3, 0},
        {load, 2, 0}, {load, 3, 0}, {less, 0, 0}, {if_zero, 17, 0}, {load, 3, 0}, {keep, 2, 0}, {load, 0, 0}, {print, 0, 0},
        {load, 1, 0}, {load, 3, 0}, {add, 0, 0}, {keep, 1, 0}, {load, 0, 0}, {push, 0, 1}, {jump, 26, 0},
        {load, 1, 0}, {give, 0, 0},
        {take, 0, 0}, {keep, 0, 0}, {jump, 4, 0}},
    {   /* 4: numbers of a simple generator, mixed */
        {load, 1, 0}, {push, 0, 1103515245}, {times, 0, 0}, {push, 0, 12345}, {add, 0, 0}, {keep, 1, 0},
        {load, 2, 0}, {load, 1, 0}, {push, 0, 65536}, {divide, 0, 0}, {differ, 0, 0}, {keep, 2, 0},
        {load, 0, 0}, {push, 0, 1}, {take, 0, 0}, {keep, 0, 0}, {load, 0, 0}, {if_zero, 19, 0}, {jump, 0, 0}, {load, 2, 0}, {give, 0, 0}},
    {   /* 5: calls of the others */
        {load, 0, 0}, {call, 1, 0}, {load, 0, 0}, {push, 0, 12}, {call, 2, 1}, {add, 0, 0},
        {load, 0, 0}, {push, 0, 7}, {push, 0, 0}, {call, 3, 4}, {differ, 0, 0}, {give, 0, 0}},
};

static u64 printed;                                   /* what `print` had, all in one number */
static void do_print(u64 n) { printed = printed * 31 + n; }

static u64 interpret(u32 number, const u64 *arguments, u32 count)
{
    u64 variable[variables] = {0}, stack[16];
    u32 top = 0;
    for (u32 k = 0; k < count; k++)
        variable[k] = arguments[k];
    for (const step *s = code_of[number];; s++) {
        const u64 b = top ? stack[top - 1] : 0, a = top > 1 ? stack[top - 2] : 0;
        switch (s->what) {
        case push: stack[top++] = (u64)(long)s->number; break;
        case load: stack[top++] = variable[s->argument]; break;
        case keep: variable[s->argument] = b, top--; break;
        case add: stack[--top - 1] = a + b; break;
        case take: stack[--top - 1] = a - b; break;
        case times: stack[--top - 1] = a * b; break;
        case divide: stack[--top - 1] = a / b; break;
        case rest: stack[--top - 1] = a % b; break;
        case both: stack[--top - 1] = a & b; break;
        case differ: stack[--top - 1] = a ^ b; break;
        case less: stack[--top - 1] = a < b; break;
        case equal: stack[--top - 1] = a == b; break;
        case jump: s = code_of[number] + s->argument - 1; break;
        case if_zero: top--; if (!b) s = code_of[number] + s->argument - 1; break;
        case call: top -= (u32)s->argument; stack[top] = interpret((u32)s->number, stack + top, (u32)s->argument); top++; break;
        case give: return b;
        case print: do_print(b), top--; break;
        }
    }
}

/* The compiled functions: the arguments come in rdi, rsi, rdx, rcx, the result in rax. The bytecode's stack is the machine's
 * own, its variables lie below rbp. */
static u8 *memory_for_code, *place;
static u8 *made[functions];
enum { size_for_code = 1 << 18 };

static void put_bytes(const char *bytes, u32 count)
{
    while (count--)
        *place++ = (u8)*bytes++;
}
#define PUT(bytes) put_bytes(bytes, sizeof bytes - 1)

static void put_number(long n)
{
    for (u32 k = 0; k < 4; k++, n >>= 8)
        *place++ = (u8)n;
}

/* A slot of the call that is not made yet: e8 with the distance to the first piece of code, then the function's number in an
 * instruction that does nothing, nopl n(%rax). */
static u8 *first_time;
u8 *compile(u8 *after);

__asm__(".text\nenter_compiler:\n"                    /* the return address is behind the call to be changed */
        " pushq %rdi\n pushq %rsi\n pushq %rdx\n pushq %rcx\n movq 32(%rsp), %rdi\n movq %rsp, %rbx\n andq $-16, %rsp\n call compile\n"
        " movq %rbx, %rsp\n popq %rcx\n popq %rdx\n popq %rsi\n popq %rdi\n jmp *%rax\n");
extern const u8 enter_compiler[];

static u8 *compile_function(u32 number)
{
    u8 *const begin = place;
    u8 *at[most_steps];
    struct {
        u8 *from;
        int to;
    } jumps[most_steps];
    u32 count = 0;
    PUT("\x55\x48\x89\xE5\x53\x50\x48\x83\xEC\x40");  /* push rbp; mov rbp, rsp; push rbx; push rax; sub rsp, 64 */
    PUT("\x48\x89\x7D\xB0\x48\x89\x75\xB8\x48\x89\x55\xC0\x48\x89\x4D\xC8");     /* mov [rbp - 80 + 8 n], rdi, rsi, rdx, rcx */
    PUT("\x31\xC0\x48\x89\x45\xD0\x48\x89\x45\xD8\x48\x89\x45\xE0\x48\x89\x45\xE8");            /* the others are 0 */
    static const char *const calculates[] = {
        [add] = "\x48\x01\xC8", [take] = "\x48\x29\xC8", [both] = "\x48\x21\xC8", [differ] = "\x48\x31\xC8"};
    int last = 0;                                     /* the last step a jump goes to */
    for (int n = 0;; n++) {
        const step s = code_of[number][n];
        at[n] = place;
        switch (s.what) {
        case push: PUT("\x68"), put_number(s.number); break;
        case load: PUT("\xFF\x75"), *place++ = (u8)(-80 + 8 * s.argument); break;
        case keep: PUT("\x8F\x45"), *place++ = (u8)(-80 + 8 * s.argument); break;
        case add: case take: case both: case differ:
            PUT("\x59\x58"), put_bytes(calculates[s.what], 3), PUT("\x50"); break;             /* pop rcx; pop rax; ...; push rax */
        case times: PUT("\x59\x58\x48\x0F\xAF\xC1\x50"); break;
        case divide: PUT("\x59\x58\x31\xD2\x48\xF7\xF1\x50"); break;
        case rest: PUT("\x59\x58\x31\xD2\x48\xF7\xF1\x52"); break;
        case less: PUT("\x59\x58\x31\xD2\x48\x39\xC8\x0F\x92\xC2\x52"); break;                 /* cmp rax, rcx; setb dl; push rdx */
        case equal: PUT("\x59\x58\x31\xD2\x48\x39\xC8\x0F\x94\xC2\x52"); break;
        case jump: case if_zero:
            if (s.what == jump)
                PUT("\xE9");
            else
                PUT("\x58\x48\x85\xC0\x0F\x84");      /* pop rax; test rax, rax; je */
            jumps[count].from = place, jumps[count++].to = s.argument;
            last = last < s.argument ? s.argument : last;
            put_number(0);
            break;
        case call:
            for (int k = s.argument - 1; k >= 0; k--)
                put_bytes("\x5F\x5E\x5A\x59" + k, 1);  /* pop rdi, rsi, rdx, rcx */
            PUT("\xE8"), put_number(first_time - place - 4);
            PUT("\x0F\x1F\x40"), *place++ = (u8)s.number;
            PUT("\x50");
            break;
        case give: PUT("\x58\x48\x83\xC4\x48\x5B\x5D\xC3"); break;     /* pop rax; add rsp, 72; pop rbx; pop rbp; ret */
        case print: PUT("\x5F\x48\xB8"), put_number((long)do_print), put_number((long)do_print >> 32), PUT("\xFF\xD0"); break;
        }
        if (n >= last && (s.what == give || s.what == jump))
            break;
    }
    for (u32 k = 0; k < count; k++) {
        u8 *const end = place;
        place = jumps[k].from;
        put_number(at[jumps[k].to] - place - 4);
        place = end;
    }
    while ((u64)place % 16)
        *place++ = 0xCC;
    return begin;
}

/* A call that has been made once goes to its function from then on. */
u8 *compile(u8 *after)
{
    const u32 number = after[3];
    if (!made[number])
        made[number] = compile_function(number);
    u8 *const end = place;
    place = after - 4;
    put_number(made[number] - after);
    place = end;
    return made[number];
}

typedef u64 compiled(u64, u64, u64);

static void compare(u32 number, u64 a, u64 b)
{
    const u64 arguments[3] = {a, b, 0};
    printed = 0;
    const u64 wanted = interpret(number, arguments, 3), shown = printed;
    printed = 0;
    if (!made[number])
        made[number] = compile_function(number);
    const u64 got = ((compiled *)made[number])(a, b, 0);
    say("function ");
    say_number(number, 10);
    say(" of ");
    say_number(a, 10);
    say(" and ");
    say_number(b, 10);
    say(": ");
    say_number(got, 10);
    say(", ");
    say_number(printed, 16);
    say(got == wanted && printed == shown ? "\n" : ", which is wrong\n");
    failed += got != wanted || printed != shown;
}

int program(const u64 *stack)
{
    (void)stack;
    memory_for_code = place = memory(size_for_code, all);
    for (int round = 0; round < 40; round++) {        /* all of it again, in the same memory or behind the last */
        if (round % 8 == 0)
            place = memory_for_code;
        first_time = place;
        PUT("\x48\xB8"), put_number((long)enter_compiler), put_number((long)enter_compiler >> 32), PUT("\xFF\xE0");       /* mov rax; jmp rax */
        for (u32 k = 0; k < functions; k++)
            made[k] = 0;
        compare(5, 6 + (u64)round % 7, 0);
        if (round % 10 == 0) {
            compare(0, 20 + (u64)round / 10, 0);
            compare(1, 1071 * 7919, 462 * 7919);
            compare(3, 300 + (u64)round, 0);
            compare(4, 5000, 1);
        }
    }
    return failed;
}
