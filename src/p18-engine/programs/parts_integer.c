/* Whole numbers, in parts (parts.h): each part leans on other instructions. */
#include "parts.h"

/* SHA-256's rounds (FIPS 180-4) with made-up constants: 32 bits, additions and turns */

static u32 turn(u32 x, int by) { return x >> by | x << (32 - by); }

never_inline static void hash_block(u32 *h, const u32 *block)
{
    u32 w[64];
    for (int t = 0; t < 16; t++)
        w[t] = block[t];
    for (int t = 16; t < 64; t++)
        w[t] = (turn(w[t - 2], 17) ^ turn(w[t - 2], 19) ^ w[t - 2] >> 10) + w[t - 7]
               + (turn(w[t - 15], 7) ^ turn(w[t - 15], 18) ^ w[t - 15] >> 3) + w[t - 16];
    u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], i = h[7];
    for (int t = 0; t < 64; t++) {
        u32 one = i + (turn(e, 6) ^ turn(e, 11) ^ turn(e, 25)) + ((e & f) ^ (~e & g)) + 0x428A2F98u * (u32)(t + 1) + w[t];
        u32 two = (turn(a, 2) ^ turn(a, 13) ^ turn(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        i = g, g = f, f = e, e = d + one, d = c, c = b, b = a, a = one + two;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += i;
}

static u64 hash(u64 length)
{
    u32 h[8] = {1, 2, 3, 4, 5, 6, 7, 8}, block[16];
    while (length--) {
        for (int k = 0; k < 16; k++)
            block[k] = (u32)(length + k) ^ h[k & 7];
        hash_block(h, block);
    }
    return (u64)h[0] << 32 | h[7];
}

/* quicksort of 40 numbers: comparisons, jumps that are hard to foresee, loads and stores of 64 bits */

never_inline static void quick(u64 *a, long low, long high)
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
        if (low < j)
            quick(a, low, j);
        low = i;
    }
}

static u64 sort(u64 length)
{
    static u64 numbers[40];
    u64 sum = 0;
    while (length--) {
        for (int k = 0; k < 40; k++)
            numbers[k] = random_number();
        quick(numbers, 0, 39);
        sum = mixed(sum, numbers[20]);
    }
    return sum;
}

/* a product of numbers of 12 digits of 64 bits: mul, add and adc */

never_inline static void product(u64 *out, const u64 *a, const u64 *b)
{
    for (int k = 0; k < 24; k++)
        out[k] = 0;
    for (int i = 0; i < 12; i++) {
        u64 carry = 0;
        for (int j = 0; j < 12; j++) {
            unsigned __int128 t = (unsigned __int128)a[i] * b[j] + out[i + j] + carry;
            out[i + j] = (u64)t;
            carry = (u64)(t >> 64);
        }
        out[i + 12] = carry;
    }
}

static u64 digits(u64 length)
{
    static u64 a[12], b[12], out[24];
    for (int k = 0; k < 12; k++)
        a[k] = random_number(), b[k] = random_number();
    while (length--) {
        product(out, a, b);
        a[length % 12] ^= out[5], b[length % 12] ^= out[17];
    }
    return out[11];
}

/* sums that carry from word to word, as numbers of many digits are added: adc and sbb in a chain */

static u64 carries(u64 length)
{
    static u64 a[64], b[64];
    for (int k = 0; k < 64; k++)
        a[k] = random_number(), b[k] = random_number();
    while (length--)
        for (int round = 0; round < 4; round++) {
            u64 *x = a, *y = b, n = 64, t;
#ifdef __aarch64__
            u64 u;
            __asm__ volatile("adds xzr, xzr, xzr\n1:\tldr %3, [%0]\n\tldr %4, [%1], #8\n\tadcs %3, %3, %4\n\tstr %3, [%0], #8\n\tsub %2, %2, #1\n\tcbnz %2, 1b"
                             : "+r"(x), "+r"(y), "+r"(n), "=&r"(t), "=&r"(u) : : "cc", "memory");
#else
            __asm__ volatile("clc\n1:\tmovq (%0), %3\n\tadcq (%1), %3\n\tmovq %3, (%0)\n\tleaq 8(%0), %0\n\tleaq 8(%1), %1\n\tdecq %2\n\tjnz 1b"
                             : "+r"(x), "+r"(y), "+r"(n), "=&r"(t) : : "cc", "memory");
#endif
        }
    return mixed(a[63], a[0]);
}

/* bytes: a sum over them, the length of what two texts have in common, a table of counts */

static u64 bytes(u64 length)
{
    static u8 one[128], two[128];
    static u32 count[256];
    for (int k = 0; k < 128; k++)
        one[k] = two[k] = (u8)random_number();
    u64 sum = 14695981039346656037ul;
    while (length--) {
        for (int k = 0; k < 96; k++)
            sum = mixed(sum, one[k]);
        int same = 0;
        while (same < 100 && one[same] == two[same])
            same++;
        for (int k = 0; k < 40; k++)
            count[one[k]]++;
        one[length & 127] = two[length & 127] = (u8)sum;
        sum += (u64)same + count[7];
    }
    return sum;
}

/* a number written in decimal and read back */

static u64 decimal(u64 length)
{
    char line[24];
    u64 sum = 0;
    while (length--)
        for (int round = 0; round < 4; round++) {
            u64 n = random_number(), back = 0;
            u32 count = 0;
            do
                line[count++] = (char)('0' + n % 10);
            while (n /= 10);
            while (count)
                back = 10 * back + (u64)(line[--count] - '0');
            sum = mixed(sum, back);
        }
    return sum;
}

/* div and idiv, of 32 and 64 bits */

static u64 divide(u64 length)
{
    u64 sum = 0;
    while (length--)
        for (int k = 0; k < 32; k++) {
            u64 a = random_number(), b = a >> 40 | 1;
            sum += a / b + a % b;
            sum ^= (u64)((long)a / (long)(b + 2));
            sum += (u32)a / ((u32)b | 1);
        }
    return sum;
}

/* calls that go deep, and calls through a table */

never_inline static u64 fibonacci(u64 n) { return n < 2 ? n : fibonacci(n - 1) + fibonacci(n - 2); }

static u64 calls(u64 length)
{
    u64 sum = 0;
    while (length--)
        sum = mixed(sum, fibonacci(9 + (sum & 1)));
    return sum;
}

typedef u64 work(u64 a, u64 b);
static u64 add(u64 a, u64 b) { return a + b; }
static u64 take(u64 a, u64 b) { return a - b; }
static u64 times(u64 a, u64 b) { return a * b; }
static u64 unlike(u64 a, u64 b) { return a ^ b; }
static work *volatile functions[4] = {add, take, times, unlike};

static u64 table(u64 length)
{
    u64 a = 1, b = 0x9E3779B97F4A7C15ul;
    while (length--)
        for (int k = 0; k < 80; k++) {
            a = functions[a >> 61 & 3](a, b);
            b += 0x9E3779B97F4A7C15ul;
        }
    return a;
}

/* a list and a tree of small records: loads that wait for each other, compared and followed */

static u64 records(u64 length)
{
    static struct record { u64 key; struct record *less, *more; } tree[256], *top;
    if (!top) {
        for (int k = 0; k < 256; k++) {
            struct record **at = &top;
            tree[k].key = random_number();
            while (*at)
                at = tree[k].key < (*at)->key ? &(*at)->less : &(*at)->more;
            *at = &tree[k];
        }
    }
    u64 sum = 0;
    while (length--)
        for (int k = 0; k < 16; k++) {
            u64 key = random_number();
            for (const struct record *r = top; r; r = key < r->key ? r->less : r->more)
                sum += r->key;
        }
    return sum;
}

/* choices without jumps: cmp, setcc, cmovcc; ccmp, csel, csinc and their kin */

static u64 choose(u64 length)
{
    u64 sum = 0;
    while (length--)
        for (int k = 0; k < 40; k++) {
            u64 r = random_number(), n = r >> 32, m = (u32)r, t;
#ifdef __aarch64__
            __asm__("cmp %1, %2\n\tcsel %1, %1, %2, hi\n\tcset %0, hs\n\tccmp %w1, %w2, #3, ne\n\tcsneg %2, %2, %0, gt\n\tccmn %2, #5, #8, vs\n\tcinc %0, %0, mi"
                    : "=&r"(t), "+r"(n), "+r"(m) : : "cc");
#else
            __asm__("cmpq %2, %1\n\tcmovbq %2, %1\n\tsetaeb %b0\n\tmovzbl %b0, %k0\n\tcmpl %k2, %k1\n\tcmovgl %k0, %k2\n\ttestq %2, %2\n\tsetsb %b0"
                    : "=&q"(t), "+r"(n), "+r"(m) : : "cc");
#endif
            sum += n ^ m ^ (t & 1);
        }
    return sum;
}

/* shifts and turns by a number that is not known beforehand, and shld */

static u64 shifts(u64 length)
{
    u64 sum = 0;
    while (length--)
        for (int k = 0; k < 40; k++) {
            u64 r = random_number(), by = r >> 58, a = r, b = ~r;
#ifdef __aarch64__
            __asm__("lsl %0, %0, %2\n\tlsr %w1, %w1, %w2\n\tror %0, %0, %2\n\tasr %1, %1, %2\n\textr %0, %1, %0, #23\n\tror %w0, %w0, %w2\n\tbfi %1, %0, #7, #30"
                    : "+r"(a), "+r"(b) : "r"(by));
#else
            __asm__("shlq %%cl, %0\n\tshrl %%cl, %k1\n\trolq %%cl, %0\n\tsarq %%cl, %1\n\tshldq %%cl, %0, %1\n\trorl %%cl, %k0" : "+r"(a), "+r"(b), "+c"(by) : : "cc");
#endif
            sum += a ^ b;
        }
    return sum;
}

/* bits looked for, tested and counted, bytes turned round */

#ifdef __aarch64__
static u64 ones(u64 v)                                /* cnt is an instruction of vector registers */
{
    u64 n = 0;
    for (; v; v &= v - 1)
        n++;
    return n;
}
#else
#define ones(v) ((u64)__builtin_popcountl(v))
__attribute__((target("popcnt")))
#endif
static u64 bits(u64 length)
{
    u64 sum = 0;
    while (length--)
        for (int k = 0; k < 40; k++) {
            u64 r = random_number() | 1ul << 40, low, high;
#ifdef __aarch64__
            __asm__("rbit %0, %2\n\tclz %0, %0\n\tcls %1, %2\n\tadd %1, %1, %2, uxtb #3" : "=&r"(low), "=&r"(high) : "r"(r));
#else
            __asm__("bsfq %2, %0\n\tbsrq %2, %1" : "=r"(low), "=r"(high) : "r"(r) : "cc");
#endif
            sum += ones(r) + low + high + (r >> (sum & 63) & 1);
            sum ^= __builtin_bswap64(r);
        }
    return sum;
}

/* rep movsb, rep stosq and repne scasb over 64 to 256 bytes; ldp and stp, and a load of a byte that moves its address */

static u64 strings(u64 length)
{
    static u8 from[256], to[256];
    u64 sum = 1;
    __builtin_memset(from, 1, sizeof from);
    while (length--) {
        void *d = to, *s = from;
        u64 n = 256;
        from[length & 255] = (u8)sum | 1;
#ifdef __aarch64__
        __asm__ volatile("1:\tldp x8, x9, [%1], #32\n\tldp x10, x11, [%1, #-16]\n\tstp x8, x9, [%0], #32\n\tstp x10, x11, [%0, #-16]\n\tsubs %2, %2, #32\n\tb.ne 1b"
                         : "+r"(d), "+r"(s), "+r"(n) : : "x8", "x9", "x10", "x11", "cc", "memory");
        d = from, n = 8;
        __asm__ volatile("1:\tstp %2, %2, [%0], #16\n\tsubs %1, %1, #2\n\tb.gt 1b" : "+r"(d), "+r"(n) : "r"(sum | 0x0101010101010101) : "cc", "memory");
        to[200] = 0, d = to, n = 256;
        __asm__ volatile("1:\tldrb w8, [%0], #1\n\tsub %1, %1, #1\n\tcbz w8, 2f\n\tcbnz %1, 1b\n2:" : "+r"(d), "+r"(n) : : "x8", "memory");
#else
        __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
        d = from, n = 8;
        __asm__ volatile("rep stosq" : "+D"(d), "+c"(n) : "a"(sum | 0x0101010101010101) : "memory");
        to[200] = 0, d = to, n = 256;                 /* the only 0: scasb goes as far each time */
        __asm__ volatile("repne scasb" : "+D"(d), "+c"(n) : "a"(0) : "cc", "memory");
#endif
        sum = mixed(sum, n + to[100]);
    }
    return sum;
}

/* locked instructions, with no other thread: qemu-x86_64 makes atomic instructions of them only when there is one */

static u64 locked(u64 length)
{
    static u64 shared;
    u64 sum = 0;
    while (length--)
        for (int k = 0; k < 40; k++) {
            sum += __atomic_fetch_add(&shared, sum | 1, __ATOMIC_SEQ_CST);
            u64 found = shared;
            __atomic_compare_exchange_n(&shared, &found, found ^ sum, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            __atomic_fetch_or((u32 *)&shared, 4, __ATOMIC_SEQ_CST);
        }
    return sum ^ shared;
}

static const part parts[] = {
    {"hash", hash}, {"sort", sort}, {"digits", digits}, {"carries", carries}, {"bytes", bytes}, {"decimal", decimal},
    {"divide", divide}, {"calls", calls}, {"table", table}, {"records", records}, {"choose", choose}, {"shifts", shifts},
    {"bits", bits}, {"strings", strings}, {"locked", locked}, {0, 0},
};
