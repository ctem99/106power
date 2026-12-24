/* Floating point with the C library: systems of equations, Fourier transforms, and numbers printed and read back, each with
 * float, double and long double. Everything printed is exact (%a) or has all its digits, so that one wrong bit is seen. The
 * exit status is the number of checks that failed. */
#include <complex.h>
#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failed;

static void check(int good, const char *what)
{
    printf("%s: %s\n", what, good ? "yes" : "NO");
    failed += !good;
}

static uint64_t seed = 88172645463325252u;
static uint64_t random_number(void)                   /* xorshift */
{
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

static uint64_t mixed = 14695981039346656037u;         /* of all results; printed after each part (FNV-1a) */
static void mix(const void *at, size_t size)
{
    for (const unsigned char *p = at; size--; p++)
        mixed = (mixed ^ *p) * 1099511628211u;
}

static void show_mixed(const char *what)
{
    printf("%s: %016llx\n", what, (unsigned long long)mixed);
    mixed = 14695981039346656037u;
}

/* A system of equations solved by elimination, its determinant, and how far the solution is off */
#define SYSTEM(name, real, bytes, absolute, format)                                                                     \
    static void name(int n)                                                                                             \
    {                                                                                                                   \
        static real a[96][96], kept[96][96], b[96], x[96], product[96][96];                                             \
        for (int i = 0; i < n; i++) {                                                                                   \
            for (int j = 0; j < n; j++)                                                                                 \
                kept[i][j] = a[i][j] = (real)(int64_t)random_number() / (real)(1ull << 62);                             \
            b[i] = x[i] = (real)(i + 1) / 3;                                                                            \
        }                                                                                                               \
        for (int i = 0; i < n; i++)                                                                                     \
            for (int j = 0; j < n; j++) {                                                                               \
                real s = 0;                                                                                             \
                for (int k = 0; k < n; k++)                                                                             \
                    s += a[i][k] * a[k][j];                                                                             \
                product[i][j] = s;                                                                                      \
            }                                                                                                           \
        real determinant = 1, off = 0;                                                                                  \
        for (int k = 0; k < n; k++) {                                                                                   \
            int best = k;                                                                                               \
            for (int i = k + 1; i < n; i++)                                                                             \
                if (absolute(a[i][k]) > absolute(a[best][k]))                                                           \
                    best = i;                                                                                           \
            if (best != k) {                                                                                            \
                for (int j = 0; j < n; j++) {                                                                           \
                    real t = a[k][j];                                                                                   \
                    a[k][j] = a[best][j];                                                                               \
                    a[best][j] = t;                                                                                     \
                }                                                                                                       \
                real t = x[k];                                                                                          \
                x[k] = x[best];                                                                                         \
                x[best] = t;                                                                                            \
                determinant = -determinant;                                                                             \
            }                                                                                                           \
            determinant *= a[k][k];                                                                                     \
            for (int i = k + 1; i < n; i++) {                                                                           \
                real f = a[i][k] / a[k][k];                                                                             \
                for (int j = k; j < n; j++)                                                                             \
                    a[i][j] -= f * a[k][j];                                                                             \
                x[i] -= f * x[k];                                                                                       \
            }                                                                                                           \
        }                                                                                                               \
        for (int k = n - 1; k >= 0; k--) {                                                                              \
            for (int j = k + 1; j < n; j++)                                                                             \
                x[k] -= a[k][j] * x[j];                                                                                 \
            x[k] /= a[k][k];                                                                                            \
            mix(&x[k], bytes);                                                                                          \
        }                                                                                                               \
        for (int i = 0; i < n; i++) {                                                                                   \
            real s = -b[i];                                                                                             \
            for (int j = 0; j < n; j++) {                                                                               \
                s += kept[i][j] * x[j];                                                                                 \
                mix(&product[i][j], bytes);                                                                             \
            }                                                                                                           \
            off = absolute(s) > off ? absolute(s) : off;                                                                \
        }                                                                                                               \
        printf(#real ", %d equations: determinant " format ", off by " format "\n", n, determinant, off);               \
        show_mixed("  solution and square");                                                                            \
    }

/* A Fourier transform there and back; the roots of 1 come from the library's sine and cosine */
#define TRANSFORM(name, real, bytes, sine, cosine, root, format)                                                        \
    static void name##_once(real complex *z, int n, int sign)                                                           \
    {                                                                                                                   \
        for (int i = 1, j = 0; i < n; i++) {                                                                            \
            int bit = n >> 1;                                                                                           \
            for (; j & bit; bit >>= 1)                                                                                  \
                j ^= bit;                                                                                               \
            j ^= bit;                                                                                                   \
            if (i < j) {                                                                                                \
                real complex t = z[i];                                                                                  \
                z[i] = z[j];                                                                                            \
                z[j] = t;                                                                                               \
            }                                                                                                           \
        }                                                                                                               \
        for (int size = 2; size <= n; size *= 2)                                                                        \
            for (int k = 0; k < size / 2; k++) {                                                                        \
                real angle = (real)(sign * 2 * 3.14159265358979323846264338327950288L * k / size);                      \
                real complex w = cosine(angle) + sine(angle) * I;                                                       \
                for (int i = k; i < n; i += size) {                                                                     \
                    real complex t = w * z[i + size / 2];                                                               \
                    z[i + size / 2] = z[i] - t;                                                                         \
                    z[i] += t;                                                                                          \
                }                                                                                                       \
            }                                                                                                           \
    }                                                                                                                   \
    static void name(int n)                                                                                             \
    {                                                                                                                   \
        static real complex z[1 << 12], first[1 << 12];                                                                 \
        real off = 0;                                                                                                   \
        for (int k = 0; k < n; k++)                                                                                     \
            first[k] = z[k] = (real)(random_number() >> 40) / 1000 + (real)(random_number() >> 44) / 7 * I;             \
        name##_once(z, n, -1);                                                                                          \
        for (int k = 0; k < n; k++) {                                                                                   \
            real parts[2] = {__real__ z[k], __imag__ z[k]};                                                             \
            mix(&parts[0], bytes);                                                                                      \
            mix(&parts[1], bytes);                                                                                      \
        }                                                                                                               \
        printf(#real ", transform of %d: " format " " format "\n", n, __real__ z[1], __imag__ z[1]);                    \
        name##_once(z, n, 1);                                                                                           \
        for (int k = 0; k < n; k++) {                                                                                   \
            real x = __real__ z[k] / n - __real__ first[k], y = __imag__ z[k] / n - __imag__ first[k];                  \
            real d = root(x * x + y * y);                                                                               \
            off = d > off ? d : off;                                                                                    \
        }                                                                                                               \
        printf("  and back, off by " format "\n", off);                                                                 \
        show_mixed("  transform");                                                                                      \
    }

SYSTEM(system_float, float, 4, fabsf, "%.9g")
SYSTEM(system_double, double, 8, fabs, "%.17g")
SYSTEM(system_long, long double, 10, fabsl, "%.21Lg")
TRANSFORM(transform_float, float, 4, sinf, cosf, sqrtf, "%.9g")
TRANSFORM(transform_double, double, 8, sin, cos, sqrt, "%.17g")
TRANSFORM(transform_long, long double, 10, sinl, cosl, sqrtl, "%.21Lg")

/* Numbers printed and read */

static const double doubles[] = {
    0, -0.0, 1, -1, 0.1, 1.0 / 3, 2.0 / 3, 1e23, 8.5, 2.5, 0.5, 123456789, 1e15, 1e16, 1e17, 1e-5, 1e-4, 999999.5, 9999995, DBL_MAX,
    DBL_MIN, DBL_EPSILON, 4.9406564584124654e-324, 2.2250738585072009e-308, 3.141592653589793, INFINITY, -INFINITY, NAN,
};

static void printed(void)
{
    static const char *const forms[] = {"%g", "%.17g", "%e", "%.0e", "%f", "%.0f", "%.3f", "%a", "%.2a", "%#g", "%+012.4f", "%-14.3e|", "% G"};
    static const char *const long_forms[] = {"%Lg", "%.21Lg", "%Le", "%.0Lf", "%La", "%.3La", "%+.12Lf"};
    const long double longs[] = {0.0L, -1.0L, 0.1L, 1.0L / 3, 1e100L, LDBL_MAX, LDBL_MIN, LDBL_EPSILON, 3.6451995318824746025e-4951L, INFINITY};
    char line[6000];
    for (size_t f = 0; f < sizeof forms / sizeof *forms; f++) {
        printf("%s:", forms[f]);
        for (size_t k = 0; k < sizeof doubles / sizeof *doubles; k++) {
            int size = snprintf(line, sizeof line, forms[f], doubles[k]);
            printf(size > 40 ? " %.24s..." : " %s", line);
            mix(line, size);
        }
        puts("");
    }
    for (size_t f = 0; f < sizeof long_forms / sizeof *long_forms; f++) {
        printf("%s:", long_forms[f]);
        for (size_t k = 0; k < sizeof longs / sizeof *longs; k++) {
            int size = snprintf(line, sizeof line, long_forms[f], longs[k]);
            printf(size > 40 ? " %.30s..." : " %s", line);
            mix(line, size);
        }
        puts("");
    }
    show_mixed("all of their digits");
}

static void read_back(void)
{
    static const char *const texts[] = {
        "0x1.8p3", "0x.0000000000001p-1022", "1e-400", "1e400", "-1e-324", "2.4703282292062327e-324", "2.4703282292062328e-324",
        "9007199254740993", "9007199254740992.99999", "1.7976931348623158e308", "1.7976931348623159e308", "infinity", "nan", "12abc", ".5e",
        "0.1000000000000000055511151231257827021181583404541015625", "1.00000000000000011102230246251565404", "3.6e-4951", "1.2e4932",
    };
    static const struct {
        int mode;
        const char *name;
    } modes[] = {{FE_TONEAREST, "to nearest"}, {FE_DOWNWARD, "down"}, {FE_UPWARD, "up"}, {FE_TOWARDZERO, "to zero"}};
    for (size_t m = 0; m < 4; m++) {
        fesetround(modes[m].mode);
        printf("rounding %s: %.3f %.0f %.2e %.4Lg, 1/3 %a %La\n", modes[m].name, 0.0625, 2.5, -1.255e-7, 0.33335L,
               1 / *(volatile double *)&doubles[2] / 3, 1 / (long double)*(volatile double *)&doubles[2] / 3);
        for (size_t k = 0; k < sizeof texts / sizeof *texts; k++) {
            char *end[3];
            errno = 0;
            double d = strtod(texts[k], &end[0]);
            int wrong = errno;
            float f = strtof(texts[k], &end[1]);
            long double l = strtold(texts[k], &end[2]);
            printf("  %.24s: %a %a %La, %d read, error %d\n", texts[k], f, d, l, (int)(end[0] - texts[k]), wrong);
        }
    }
    fesetround(FE_TONEAREST);

    int same = 0, same_long = 0, many = 4000;
    for (int k = 0; k < many; k++) {
        union {
            uint64_t bits;
            double value;
        } d = {random_number()}, back;
        union {
            struct {
                uint64_t digits;
                uint16_t exponent;
            } bits;
            long double value;
        } l, again;
        char line[64];
        if (!isfinite(d.value))
            d.bits &= ~(1ull << 62);
        sprintf(line, "%.17g", d.value);
        mix(line, strlen(line));
        back.value = strtod(line, 0);
        same += back.bits == d.bits;
        l.bits.digits = random_number() | 1ull << 63;
        l.bits.exponent = random_number() % 0x7FFF;
        l.bits.exponent += !l.bits.exponent;
        sprintf(line, "%.21Lg", l.value);
        mix(line, strlen(line));
        again.value = strtold(line, 0);
        same_long += again.bits.digits == l.bits.digits && again.bits.exponent == l.bits.exponent;
    }
    check(same == many, "doubles read back as they were");
    check(same_long == many, "long doubles read back as they were");
    show_mixed("their digits");
}

int main(void)
{
    system_float(40);
    system_double(96);
    system_long(64);
    transform_float(1 << 10);
    transform_double(1 << 12);
    transform_long(1 << 9);
    printed();
    read_back();
    return failed;
}
