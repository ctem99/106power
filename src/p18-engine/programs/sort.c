/* Sorts numbers in two ways that have to agree, and sums whole and floating-point numbers, one sum by a recursion of
 * 100000 calls. The exit status comes from the sums. */
#include "start.h"

enum { many = 20000, deep = 100000 };
static u64 numbers[many], others[many], between[many];

static u64 random_number(u64 *seed)                   /* xorshift */
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 7;
    *seed ^= *seed << 17;
    return *seed;
}

static void quick(u64 *a, long low, long high)
{
    while (low < high) {
        u64 middle = a[(low + high) / 2];
        long i = low, j = high;
        while (i <= j) {
            while (a[i] < middle)
                i++;
            while (a[j] > middle)
                j--;
            if (i <= j) {
                u64 t = a[i];
                a[i++] = a[j];
                a[j--] = t;
            }
        }
        quick(a, low, j);
        low = i;
    }
}

static void merge(u64 *a, long count)
{
    if (count < 2)
        return;
    long half = count / 2, i = 0, j = half;
    merge(a, half);
    merge(a + half, count - half);
    for (long k = 0; k < count; k++)
        between[k] = j == count || (i < half && a[i] <= a[j]) ? a[i++] : a[j++];
    for (long k = 0; k < count; k++)
        a[k] = between[k];
}

__attribute__((noinline)) static u64 sum_down(const u64 *a, u64 n)
{
    if (!n)
        return 0;
    u64 rest = sum_down(a, n - 1);
    __asm__("" : "+r"(rest));                         /* so that it stays a recursion */
    return rest + a[n % many] % n;
}

static u64 bits(double value)
{
    union { double value; u64 bits; } both = {value};
    return both.bits;
}

static void result(const char *name, u64 value)
{
    say(name);
    say(" ");
    say_number(value, 10);
    say("\n");
}

int program(const u64 *stack)
{
    u64 seed = 88172645463325252ul, whole = 0, unlike = 0;
    (void)stack;
    for (long k = 0; k < many; k++)
        whole += numbers[k] = others[k] = random_number(&seed) >> (k % 3 ? 1 : 44);
    quick(numbers, 0, many - 1);
    merge(others, many);
    for (long k = 0; k < many; k++) {
        unlike += numbers[k] != others[k] || (k && numbers[k - 1] > numbers[k]);
        whole -= numbers[k];
    }
    result("places where the two differ or go down:", unlike);
    result("sum before less sum after:", whole);
    result("least:", numbers[0]);
    result("middle:", numbers[many / 2]);
    result("greatest:", numbers[many - 1]);

    u32 small = 0;
    double floating = 0, inverse = 0;
    for (long k = 0; k < many; k++) {
        small += (u32)numbers[k];
        floating += (double)numbers[k];
        inverse += 1.0 / (double)(k + 1);
    }
    result("sum of the lower halves:", small);
    result("floating-point sum, its bits:", bits(floating));
    result("sum of 1/k, its bits:", bits(inverse));
    u64 down = sum_down(numbers, deep);
    result("sum by recursion:", down);
    return (int)((down ^ small ^ whole ^ unlike) % 101);
}
