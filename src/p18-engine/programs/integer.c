/* Whole numbers with the C library: SHA-256 (FIPS 180-4), a compressor whose files are packed, unpacked and compared, and
 * arithmetic with numbers of many digits. Writes integer.text, integer.packed and integer.again into the directory it is
 * started in; the exit status is the number of checks that failed. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned __int128 u128;

static int failed;

static void check(int good, const char *what)
{
    printf("%s: %s\n", what, good ? "yes" : "NO");
    failed += !good;
}

static void *memory(size_t size)
{
    void *at = calloc(1, size);
    if (!at) {
        perror("memory");
        exit(100);
    }
    return at;
}

/* SHA-256. Its constants are the first bits of the roots of the first primes, which are found here with whole numbers. */

static u32 round_key[64], first_hash[8];

static u32 root_bits(u64 prime, int cube)             /* 32 bits after the point of the square or cube root */
{
    u128 low = 0, high = (u128)1 << 37;               /* the root times 2^32 lies between */
    while (high - low > 1) {
        u128 middle = (low + high) / 2;
        if (cube ? middle * middle * middle <= (u128)prime << 96 : middle * middle <= (u128)prime << 64)
            low = middle;
        else
            high = middle;
    }
    return (u32)low;
}

static void make_constants(void)
{
    int found = 0;
    for (u64 n = 2; found < 64; n++) {
        u64 d = 2;
        while (d * d <= n && n % d)
            d++;
        if (d * d <= n)
            continue;
        if (found < 8)
            first_hash[found] = root_bits(n, 0);
        round_key[found++] = root_bits(n, 1);
    }
}

static u32 turn(u32 x, int by) { return x >> by | x << (32 - by); }

static void hash_block(u32 *h, const u8 *block)
{
    u32 w[64], v[8];
    for (int t = 0; t < 16; t++)
        w[t] = (u32)block[4 * t] << 24 | (u32)block[4 * t + 1] << 16 | (u32)block[4 * t + 2] << 8 | block[4 * t + 3];
    for (int t = 16; t < 64; t++)
        w[t] = (turn(w[t - 2], 17) ^ turn(w[t - 2], 19) ^ w[t - 2] >> 10) + w[t - 7]
               + (turn(w[t - 15], 7) ^ turn(w[t - 15], 18) ^ w[t - 15] >> 3) + w[t - 16];
    memcpy(v, h, sizeof v);
    for (int t = 0; t < 64; t++) {
        u32 a = v[0], e = v[4];
        u32 one = v[7] + (turn(e, 6) ^ turn(e, 11) ^ turn(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + round_key[t] + w[t];
        u32 two = (turn(a, 2) ^ turn(a, 13) ^ turn(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof *v);
        v[4] += one;
        v[0] = one + two;
    }
    for (int k = 0; k < 8; k++)
        h[k] += v[k];
}

static void sha256(const u8 *text, size_t size, char *name)
{
    u32 h[8];
    u8 end[128] = {0};
    size_t whole = size & ~(size_t)63, rest = size - whole, last = rest < 56 ? 64 : 128;
    memcpy(h, first_hash, sizeof h);
    for (size_t at = 0; at < whole; at += 64)
        hash_block(h, text + at);
    memcpy(end, text + whole, rest);
    end[rest] = 0x80;
    for (int k = 0; k < 8; k++)
        end[last - 1 - k] = (u8)((u64)size * 8 >> 8 * k);
    for (size_t at = 0; at < last; at += 64)
        hash_block(h, end + at);
    for (int k = 0; k < 8; k++)
        sprintf(name + 8 * k, "%08x", h[k]);
}

static void hashes(void)
{
    char name[65];
    make_constants();
    sha256((const u8 *)"abc", 3, name);
    printf("sha256 of abc: %s\n", name);
    check(!strcmp(name, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "as FIPS 180-4 has it");
    size_t size = 1000000;
    u8 *a = memory(size);
    memset(a, 'a', size);
    sha256(a, size, name);
    printf("sha256 of 1000000 times a: %s\n", name);
    for (size_t k = 0; k < 130; k += 13) {
        sha256(a, k, name);
        printf("sha256 of %zu times a: %s\n", k, name);
    }
    free(a);
}

/* The compressor: repeats are found by a table of chains, and everything goes through an arithmetic coder that learns the
 * chance of each bit. */

enum { window = 1 << 15, shortest = 3, longest = 258, slots = 1 << 13, tries = 64 };

struct coder {
    FILE *file;
    u32 low, range, code;
    u64 written;
    int carry, held;
    u8 kept;
    uint16_t literal[256], length[256], distance[1 << 15], repeat[2];
};

static void start_chances(struct coder *c)
{
    for (uint16_t *p = c->literal; p < c->repeat + 2; p++)
        *p = 1 << 11;
}

static void shift_out(struct coder *c, int carry, u32 low)
{
    if (carry || low < 0xFF000000u) {
        if (c->written++)
            putc(c->kept + carry, c->file);
        for (; c->held; c->held--)
            putc(0xFF + carry, c->file);
        c->kept = (u8)(low >> 24);
    } else {
        c->held++;
    }
    c->low = low << 8;
}

static void put_bit(struct coder *c, uint16_t *chance, int bit)
{
    u32 part = (c->range >> 12) * *chance;
    int carry = 0;
    if (bit) {
        u32 low = c->low + part;
        carry = low < part;
        c->low = low;
        c->range -= part;
        *chance -= *chance >> 5;
    } else {
        c->range = part;
        *chance += (4096 - *chance) >> 5;
    }
    c->carry |= carry;
    while (c->range < 1 << 24) {
        shift_out(c, c->carry, c->low);
        c->carry = 0;
        c->range <<= 8;
    }
}

static int get_bit(struct coder *c, uint16_t *chance)
{
    u32 part = (c->range >> 12) * *chance;
    int bit = c->code >= part;
    if (bit) {
        c->code -= part;
        c->range -= part;
        *chance -= *chance >> 5;
    } else {
        c->range = part;
        *chance += (4096 - *chance) >> 5;
    }
    while (c->range < 1 << 24) {
        c->code = c->code << 8 | (u8)getc(c->file);
        c->range <<= 8;
    }
    return bit;
}

static void put_tree(struct coder *c, uint16_t *chances, int bits, u32 value)
{
    for (u32 node = 1; bits--;) {
        int bit = value >> bits & 1;
        put_bit(c, chances + node, bit);
        node = 2 * node + bit;
    }
}

static u32 get_tree(struct coder *c, uint16_t *chances, int bits)
{
    u32 node = 1;
    for (int k = 0; k < bits; k++)
        node = 2 * node + get_bit(c, chances + node);
    return node - (1u << bits);
}

static u32 slot_of(const u8 *at) { return ((at[0] | at[1] << 8 | (u32)at[2] << 16) * 2654435761u) >> 19; }

static void pack(const u8 *text, u32 size, FILE *to)
{
    struct coder *c = memory(sizeof *c);
    int *head = memory(slots * sizeof *head), *next = memory(window * sizeof *next);
    c->file = to;
    c->range = 0xFFFFFFFFu;
    start_chances(c);
    memset(head, 0xFF, slots * sizeof *head);
    fwrite(&size, sizeof size, 1, to);
    for (u32 at = 0; at < size;) {
        u32 best = 0, far = 0;
        if (at + shortest <= size) {
            int k = head[slot_of(text + at)];
            for (int n = 0; k >= 0 && at - k < window && n < tries; n++, k = next[k % window]) {
                u32 same = 0;
                while (same < longest - 1 && at + same < size && text[k + same] == text[at + same])
                    same++;
                if (same > best)
                    best = same, far = at - k;
            }
        }
        int repeat = best >= shortest;
        put_bit(c, c->repeat, repeat);
        if (repeat) {
            put_tree(c, c->length, 8, best - shortest);
            put_tree(c, c->distance, 15, far);
        } else {
            put_tree(c, c->literal, 8, text[at]);
            best = 1;
        }
        for (; best--; at++)
            if (at + shortest <= size) {
                u32 slot = slot_of(text + at);
                next[at % window] = head[slot];
                head[slot] = at;
            }
    }
    for (int k = 0; k < 5; k++)
        shift_out(c, k ? 0 : c->carry, c->low);
    free(next);
    free(head);
    free(c);
}

static u32 unpack(FILE *from, u8 **text)
{
    struct coder *c = memory(sizeof *c);
    u32 size = 0;
    if (fread(&size, sizeof size, 1, from) != 1)
        return 0;
    c->file = from;
    c->range = 0xFFFFFFFFu;
    start_chances(c);
    for (int k = 0; k < 4; k++)
        c->code = c->code << 8 | (u8)getc(from);
    *text = memory(size + 1);
    for (u32 at = 0; at < size;) {
        if (!get_bit(c, c->repeat)) {
            (*text)[at++] = (u8)get_tree(c, c->literal, 8);
            continue;
        }
        u32 count = get_tree(c, c->length, 8) + shortest, far = get_tree(c, c->distance, 15);
        for (; count-- && at < size && far <= at; at++)
            (*text)[at] = (*text)[at - far];
        if (far > at)
            break;
    }
    free(c);
    return size;
}

static FILE *opened(const char *name, const char *how)
{
    FILE *f = fopen(name, how);
    if (!f) {
        perror(name);
        exit(100);
    }
    return f;
}

static u64 seed = 88172645463325252u;
static u64 random_number(void)                        /* xorshift */
{
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
}

static void compressor(void)
{
    static const char *const words[] = {"engine", "register", "of", "the", "a", "memory", "and", "flag", "order", "big", "little", "end"};
    FILE *f = opened("integer.text", "w");
    for (int line = 0; line < 4000; line++) {
        fprintf(f, "%5d:", line);
        for (int k = (int)(random_number() % 12); k >= 0; k--)
            fprintf(f, " %s", words[random_number() % (sizeof words / sizeof *words)]);
        fprintf(f, line % 7 ? "\n" : " %llx\n", (unsigned long long)random_number());
    }
    fclose(f);

    f = opened("integer.text", "r");
    fseek(f, 0, SEEK_END);
    u32 size = (u32)ftell(f);
    rewind(f);
    u8 *text = memory(size + 1), *again = 0;
    check(fread(text, 1, size, f) == size, "the text read");
    fclose(f);

    f = opened("integer.packed", "w+");
    pack(text, size, f);
    long packed = ftell(f);
    rewind(f);
    u32 back = unpack(f, &again);
    fclose(f);
    printf("%u bytes packed to %ld\n", size, packed);
    f = opened("integer.again", "w");
    fwrite(again, 1, back, f);
    fclose(f);
    check(back == size && !memcmp(text, again, size), "the text unpacked is the same");
    free(text);
    free(again);
}

/* Numbers of many digits: `count` digits of 64 bits, the lowest first. */

enum { digits = 160 };
typedef struct {
    int count;
    u64 digit[digits];
} number;

static void trim(number *n)
{
    while (n->count && !n->digit[n->count - 1])
        n->count--;
}

static number small(u64 value)
{
    number n = {1, {value}};
    trim(&n);
    return n;
}

static int compare(const number *a, const number *b)
{
    if (a->count != b->count)
        return a->count < b->count ? -1 : 1;
    for (int k = a->count - 1; k >= 0; k--)
        if (a->digit[k] != b->digit[k])
            return a->digit[k] < b->digit[k] ? -1 : 1;
    return 0;
}

static number sum(const number *a, const number *b)
{
    number r = {0};
    u64 carry = 0;
    int most = a->count > b->count ? a->count : b->count;
    for (r.count = 0; r.count < most || carry; r.count++) {
        u128 s = (u128)(r.count < a->count ? a->digit[r.count] : 0) + (r.count < b->count ? b->digit[r.count] : 0) + carry;
        r.digit[r.count] = (u64)s;
        carry = (u64)(s >> 64);
    }
    return r;
}

static number difference(const number *a, const number *b)     /* a is not the smaller */
{
    number r = *a;
    unsigned long long borrow = 0;
    for (int k = 0; k < a->count; k++)
        r.digit[k] = __builtin_subcll(a->digit[k], k < b->count ? b->digit[k] : 0, borrow, &borrow);
    trim(&r);
    return r;
}

static number product(const number *a, const number *b)
{
    number r = {0};
    r.count = a->count + b->count;
    for (int i = 0; i < a->count; i++) {
        u64 carry = 0;
        for (int j = 0; j < b->count; j++) {
            u128 p = (u128)a->digit[i] * b->digit[j] + r.digit[i + j] + carry;
            r.digit[i + j] = (u64)p;
            carry = (u64)(p >> 64);
        }
        r.digit[i + b->count] = carry;
    }
    trim(&r);
    return r;
}

static u64 divide_small(number *n, u64 by)            /* gives what is left */
{
    u64 left = 0;
    for (int k = n->count - 1; k >= 0; k--) {
        u128 part = (u128)left << 64 | n->digit[k];
        n->digit[k] = (u64)(part / by);
        left = (u64)(part % by);
    }
    trim(n);
    return left;
}

static number divide(const number *a, const number *b, number *left)       /* bit by bit */
{
    number q = {0};
    *left = small(0);
    q.count = a->count;
    for (int bit = a->count * 64 - 1; bit >= 0; bit--) {
        *left = sum(left, left);
        if (a->digit[bit / 64] >> bit % 64 & 1) {
            left->digit[0] |= 1;
            left->count += !left->count;
        }
        if (compare(left, b) >= 0) {
            *left = difference(left, b);
            q.digit[bit / 64] |= 1ull << bit % 64;
        }
    }
    trim(&q);
    return q;
}

static void print(const char *name, number n)
{
    static u64 part[digits * 20 / 18 + 2];
    int parts = 0;
    do
        part[parts++] = divide_small(&n, 1000000000000000000u);
    while (n.count);
    printf("%s = %llu", name, (unsigned long long)part[--parts]);
    while (parts--)
        printf("%018llu", (unsigned long long)part[parts]);
    puts("");
}

static number inverse_tangent(u64 of, const number *one)       /* of 1/of */
{
    number power = *one, r;
    divide_small(&power, of);
    r = power;
    for (u64 k = 3; power.count; k += 2) {
        divide_small(&power, of * of);
        number term = power;
        divide_small(&term, k);
        r = k & 2 ? difference(&r, &term) : sum(&r, &term);
    }
    return r;
}

static void big_numbers(void)
{
    number f = small(1), a = small(0), b = small(1), left;
    for (u64 k = 2; k <= 400; k++) {
        number n = small(k);
        f = product(&f, &n);
    }
    print("400!", f);
    for (int k = 0; k < 1000; k++) {
        number c = sum(&a, &b);
        a = b;
        b = c;
    }
    print("Fibonacci 1000", a);
    number q = divide(&f, &a, &left), back = product(&q, &a);
    print("400! / Fibonacci 1000", q);
    print("and there is left", left);
    back = sum(&back, &left);
    check(!compare(&back, &f), "the quotient times the divisor and what is left is 400!");
    for (int k = 400; k > 1; k--)
        if (divide_small(&f, k))
            failed++;
    check(f.count == 1 && f.digit[0] == 1, "400! divided by 400 to 2 is 1");

    number one = small(1), ten = small(10), four = small(4);
    for (int k = 0; k < 1010; k++)
        one = product(&one, &ten);
    number fifth = inverse_tangent(5, &one), other = inverse_tangent(239, &one);       /* Machin's formula */
    fifth = product(&fifth, &four);
    fifth = difference(&fifth, &other);
    fifth = product(&fifth, &four);
    divide_small(&fifth, 10000000000u);
    print("pi times 10^1000", fifth);
}

int main(void)
{
    hashes();
    compressor();
    big_numbers();
    return failed;
}
