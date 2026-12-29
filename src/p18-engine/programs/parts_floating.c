/* Floating point one number at a time, in parts (parts.h): scalar SSE and SSE2, then the x87. For arm64 the same parts but the last;
 * with -DVECTORS the compiler may make vectors of the loops. */
#include "parts.h"

/* GCC would turn some of these loops into packed ones, which are parts_sse.c's. */
#ifndef VECTORS
#pragma GCC optimize("no-tree-vectorize")
#endif

static double real(void) { return (double)(long)(random_number() >> 12) * 0x1p-52 + 0.5; }     /* from 0.5 to 1.5 */

static u64 bits(double d)
{
    union { double d; u64 u; } both = {d};
    return both.u;
}

/* a line of a system of equations taken from another: mulsd, addsd, subsd with operands in memory */

#define equations(name, type)                                                                                           \
    never_inline static void name##_line(type *to, const type *from, type times)                                        \
    {                                                                                                                   \
        for (int k = 0; k < 64; k++)                                                                                    \
            to[k] = to[k] * (type)0.75 - from[k] * times;                                                               \
    }                                                                                                                   \
    static u64 name(u64 length)                                                                                         \
    {                                                                                                                   \
        static type a[64], b[64];                                                                                       \
        for (int k = 0; k < 64; k++)                                                                                    \
            a[k] = (type)real(), b[k] = (type)real();                                                                   \
        while (length--) {                                                                                              \
            name##_line(a, b, (type)-0.25);                                                                             \
            name##_line(b, a, (type)-0.25);                                                                            \
        }                                                                                                               \
        return bits((double)a[5]) ^ bits((double)b[60]);                                                                \
    }
equations(equations, double)
equations(equations_float, float)
equations(equations_long, long double)

/* a polynomial, whose operations wait for each other in registers */

static u64 polynomial(u64 length)
{
    double x = real(), sum = 0;
    while (length--)
        for (int k = 0; k < 32; k++) {
            double y = 1.0 / 362880;
            y = y * x + 1.0 / 40320, y = y * x + 1.0 / 5040, y = y * x + 1.0 / 720, y = y * x + 1.0 / 120, y = y * x + 1.0 / 24;
            y = y * x + 1.0 / 6, y = y * x + 0.5, y = y * x + 1.0, y = y * x + 1.0;
            sum += y;
            x = x * 0.984375 + 0.0078125;
        }
    return bits(sum);
}

/* divsd, sqrtsd, sqrtss */

static u64 roots(u64 length)
{
    double x = real(), sum = 0;
    while (length--)
        for (int k = 0; k < 80; k++) {
            double r;
            float f = (float)x, g;
#ifdef __aarch64__
            __asm__("fsqrt %d0, %d1" : "=w"(r) : "w"(x));
            __asm__("fsqrt %s0, %s1" : "=w"(g) : "w"(f));
#else
            __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x));
            __asm__("sqrtss %1, %0" : "=x"(g) : "x"(f));
#endif
            sum += r / (x + 1.0) + (double)g;
            x = x * 0.75 + 0.25 / r;
        }
    return bits(sum);
}

/* between whole numbers, float and double */

static u64 convert(u64 length)
{
    u64 sum = 0;
    while (length--)
        for (int k = 0; k < 60; k++) {
            long n = (long)random_number() >> 20;
            double d = (double)n * 0.37;
            float f = (float)d;
            sum += (u64)(long)d + (u64)(long)(int)(f * 0x1p-20f) + bits((double)(int)n);
        }
    return sum;
}

/* ucomisd with jumps, minsd, maxsd, the sign taken away */

static u64 compare(u64 length)
{
    static double numbers[64];
    for (int k = 0; k < 64; k++)
        numbers[k] = real() - 1.0;
    double least = 1, greatest = -1, whole = 0;
    u64 above = 0;
    while (length--) {
        for (int k = 0; k < 64; k++) {
            double d = numbers[k], sized = __builtin_fabs(d);
#ifdef __aarch64__
            __asm__("fmin %d0, %d0, %d1" : "+w"(least) : "w"(d));
            __asm__("fmax %d0, %d0, %d1" : "+w"(greatest) : "w"(d));
#else
            __asm__("minsd %1, %0" : "+x"(least) : "x"(d));
            __asm__("maxsd %1, %0" : "+x"(greatest) : "x"(d));
#endif
            if (d > 0.125)
                above++;
            else if (sized < 0.25)
                above += 3;
            whole += sized;
        }
        numbers[length & 63] = -numbers[length & 63];
    }
    return bits(least) ^ bits(greatest) ^ bits(whole) ^ above;
}

#ifdef __aarch64__

/* what the vector unit has beside the operations: estimates with their steps, whole numbers, the least and the greatest */

static u64 functions(u64 length)
{
    static float a[64], b[64];
    float sum = 0;
    for (int k = 0; k < 64; k++)
        a[k] = (float)real();
    while (length--) {
        for (int k = 0; k < 64; k += 4) {
            __asm__("ldr q0, [%0]\n\tfrsqrte v1.4s, v0.4s\n\tfmul v2.4s, v0.4s, v1.4s\n\tfrsqrts v2.4s, v2.4s, v1.4s\n\tfmul v1.4s, v1.4s, v2.4s\n\t"
                    "frecpe v3.4s, v0.4s\n\tfrecps v4.4s, v3.4s, v0.4s\n\tfmul v3.4s, v3.4s, v4.4s\n\tfaddp v1.4s, v1.4s, v3.4s\n\tfrintm v5.4s, v1.4s\n\t"
                    "fsub v1.4s, v1.4s, v5.4s\n\tfmax v1.4s, v1.4s, v0.4s\n\tfcvtn v6.4h, v1.4s\n\tfcvtl v6.4s, v6.4h\n\tstr q6, [%1]"
                    : : "r"(a + k), "r"(b + k) : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "memory");
        }
        for (int k = 0; k < 64; k++)
            sum += b[k], a[k] = a[k] * 0.5f + b[63 - k] * 0.25f + 0.125f;
    }
    return bits((double)sum);
}

#else

/* the x87's functions */

static u64 functions(u64 length)
{
    long double x = (long double)real(), sum = 0;
    while (length--)
        for (int k = 0; k < 8; k++) {
            long double s, c, l, a, r;
            __asm__("fsincos" : "=t"(c), "=u"(s) : "0"(x));
            __asm__("fyl2x" : "=t"(l) : "0"(x), "u"(1.0L) : "st(1)");
            __asm__("fpatan" : "=t"(a) : "0"(c), "u"(s) : "st(1)");
            __asm__("fsqrt" : "=t"(r) : "0"(x));
            sum += s + c + l + a + r;
            x = x * 0.75L + 0.25L * r + 0.001L;
        }
    return bits((double)sum);
}

#endif

static const part parts[] = {
    {"equations", equations}, {"equations_float", equations_float}, {"polynomial", polynomial}, {"roots", roots},
    {"convert", convert}, {"compare", compare}, {"equations_long", equations_long}, {"functions", functions}, {0, 0},
};
