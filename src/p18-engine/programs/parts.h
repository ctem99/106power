/* A program of parts: `NAME PART LENGTH` does the part's work LENGTH times and prints a number made of its results, `NAME`
 * alone prints the names of its parts. The work of one time is always the same but for the numbers in it, so that the
 * difference between two lengths is the work alone, without the start (tools/p18-engine/count.sh).
 * Made as start.h says. The including file defines `parts`, ended by a part without a name. */
#include "start.h"

typedef struct {
    const char *name;
    u64 (*work)(u64 length);
} part;

static const part parts[];

#define never_inline __attribute__((noinline))

static u64 seed = 88172645463325252ul;

static inline u64 random_number(void)                 /* xorshift */
{
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

static inline u64 mixed(u64 with, u64 number) { return (with ^ number) * 1099511628211ul; }

static int equal(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

int program(const u64 *stack)
{
    const char *const *argument = (const char *const *)(stack + 1);
    if (stack[0] != 3) {
        for (const part *p = parts; p->name; p++)
            say(p->name), put('\n');
        return stack[0] != 1;
    }
    u64 length = 0;
    for (const char *s = argument[2]; *s; s++)
        length = 10 * length + (u64)(*s - '0');
    for (const part *p = parts; p->name; p++)
        if (equal(p->name, argument[1])) {
            say(p->name), put(' ');
            say_number(p->work(length), 16);
            put('\n');
            return 0;
        }
    say("no such part\n");
    return 1;
}
