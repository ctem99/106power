/* Calls through tables: a small machine whose instructions are done by a switch, which the compiler makes a jump table of,
 * by functions of a table that stays, and by functions of a table that the program changes. Ends with the call `exit`. */
#include "start.h"

typedef u64 work(u64 a, u64 b);

static u64 add(u64 a, u64 b) { return a + b; }
static u64 take(u64 a, u64 b) { return a - b; }
static u64 times(u64 a, u64 b) { return a * b; }
static u64 divide(u64 a, u64 b) { return b ? a / b : 0; }
static u64 turn(u64 a, u64 b) { return a << (b & 63) | a >> (-b & 63); }
static u64 mix(u64 a, u64 b) { return (a ^ b) * 0x9E3779B97F4A7C15ul; }

static work *const fixed[] = {add, take, times, divide, turn, mix};
static work *changing[] = {mix, turn, divide, times, take, add};
enum { works = sizeof fixed / sizeof *fixed };

__attribute__((noinline)) static u64 through(work *const *table, u64 which, u64 a, u64 b)
{
    return table[which](a, b);                        /* a jump: nothing is left to do after it */
}

__attribute__((noinline)) static u64 step(u32 code, u64 a, u64 b)
{
    switch (code) {
    case 0: return a + 3 * b;
    case 1: return through(fixed, b % works, a, b);
    case 2: return a ^ b >> 7;
    case 3: return through(changing, a % works, a, b) + 1;
    case 4: say("."); return a - 1;
    case 5: return fixed[a % works](b, a) - b;
    case 6: { work *w = changing[0]; changing[0] = changing[b % works]; changing[b % works] = w; return a; }
    case 7: return changing[b % works](a, 5) ^ 0x55;
    case 8: return __builtin_bswap64(a);
    case 9: return a % 1000003 * b;
    default: return ~a;
    }
}

int program(const u64 *stack)
{
    u64 a = 1, b = *stack ? 0x123456789ABCDEFul : 0;
    for (u32 k = 0; k < 20000; k++) {
        u64 next = step((u32)(b >> 5) % 11, a, b);
        a = b;
        b = next + k;
        if (k % 2000 == 0) {
            say("\n");
            say_number(b, 16);
            say(" ");
        }
    }
    say("\n");
    for (u32 k = 0; k < works; k++) {
        say_number(changing[k](a, 77), 16);
        say("\n");
    }
    flush();
    linux_call(call_exit, (long)(b % 97), 0, 0);
    return 98;
}
