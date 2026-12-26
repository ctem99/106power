/* Numbers in memory that all threads change at once by locked instructions, of each size, at addresses that are a multiple of it,
 * that are not, and across a cache line. The end is exact if no change was lost. */
#include "threads.h"

enum { often = 3000 };

static struct { _Alignas(64) char bytes[256]; } room;
static uint64_t slot[threads];
static unsigned __int128 wide __attribute__((aligned(16)));

#define ADDS(type, name, letter, at) \
    static void *name(void *n) \
    { \
        type *to = (type *)(room.bytes + (at)); \
        for (int k = 0; k < often; k++) { \
            type one = 1; \
            if ((k + (long)n) % 3 == 0) \
                __asm__ volatile("lock add" letter " $1, %0" : "+m"(*to) : : "cc"); \
            else if ((k + (long)n) % 3 == 1) \
                __asm__ volatile("lock xadd" letter " %1, %0" : "+m"(*to), "+q"(one) : : "cc"); \
            else \
                __asm__ volatile("lock inc" letter " %0" : "+m"(*to) : : "cc"); \
        } \
        return 0; \
    }
ADDS(uint8_t, bytes_, "b", 3)
ADDS(uint16_t, words, "w", 10)
ADDS(uint32_t, longs, "l", 16)
ADDS(uint64_t, quads, "q", 24)
ADDS(uint16_t, words_between, "w", 33)
ADDS(uint32_t, longs_between, "l", 41)
ADDS(uint64_t, quads_between, "q", 50)
ADDS(uint32_t, longs_across, "l", 126)
ADDS(uint64_t, quads_across, "q", 189)

static void *by_compare(void *n)
{
    uint64_t *to = (uint64_t *)(room.bytes + 200);
    for (int k = 0; k < often; k++) {
        uint64_t old = *to, now;
        while ((now = __sync_val_compare_and_swap(to, old, old * 3 + 1 + 0 * (long)n)) != old)
            old = now;
    }
    return 0;
}

static void *by_compare_16(void *n)
{
    (void)n;
    for (int k = 0; k < often; k++) {
        uint64_t low = 0, high = 0, new_low, new_high;
        unsigned char done;
        do {
            new_low = low + 1;
            new_high = high + 3;
            __asm__ volatile("lock cmpxchg16b %1\n\tsete %0" : "=q"(done), "+m"(wide), "+a"(low), "+d"(high) : "b"(new_low), "c"(new_high) : "cc");
        } while (!done);
    }
    return 0;
}

static void *bits(void *n)                            /* each its own bit, which nobody else may lose */
{
    uint64_t *to = (uint64_t *)(room.bytes + 208), mine = 1ull << (long)n;
    long right = 0;
    for (int k = 0; k < often; k++) {
        right += !(__sync_fetch_and_or(to, mine) & mine);
        right += (__sync_fetch_and_and(to, ~mine) & mine) != 0;
        unsigned char was;
        __asm__ volatile("lock btsq %2, %0\n\tsetc %1" : "+m"(*to), "=q"(was) : "r"((long)n + 8) : "cc");
        right += !was;
        __sync_fetch_and_xor(to, mine << 8);
    }
    return (void *)right;
}

static void *exchanged(void *n)                       /* what one puts in another one takes out: nothing is lost or doubled */
{
    uint64_t *to = (uint64_t *)(room.bytes + 216), sum = 0;
    for (uint64_t k = 0; k < often; k++)
        sum += __atomic_exchange_n(to, k * threads + (uint64_t)n, __ATOMIC_SEQ_CST);
    slot[(long)n] = sum;
    return 0;
}

static uint32_t spin;
static long under_spin;

static void *spins(void *n)
{
    (void)n;
    for (int k = 0; k < often / 4; k++) {
        while (__sync_lock_test_and_set(&spin, 1))
            while (__atomic_load_n(&spin, __ATOMIC_RELAXED))
                sched_yield();
        under_spin++;
        __sync_lock_release(&spin);
    }
    return 0;
}

#define SHOW(name, type, at) \
    at_once(name); \
    { type v; memcpy(&v, room.bytes + (at), sizeof v); number(#name, (long)v, (long)(type)((long)threads * often)); }

int main(void)
{
    SHOW(bytes_, uint8_t, 3)
    SHOW(words, uint16_t, 10)
    SHOW(longs, uint32_t, 16)
    SHOW(quads, uint64_t, 24)
    SHOW(words_between, uint16_t, 33)
    SHOW(longs_between, uint32_t, 41)
    SHOW(quads_between, uint64_t, 50)
    SHOW(longs_across, uint32_t, 126)
    SHOW(quads_across, uint64_t, 189)
    at_once(by_compare);
    uint64_t wanted = 0, got;
    for (long k = 0; k < (long)threads * often; k++)
        wanted = wanted * 3 + 1;
    memcpy(&got, room.bytes + 200, 8);
    number("by comparison", (long)got, (long)wanted);
    at_once(by_compare_16);
    number("two numbers at once", (long)(uint64_t)wide, (long)threads * often);
    number("the other one", (long)(uint64_t)(wide >> 64), 3L * threads * often);
    number("bits", at_once(bits), 3L * threads * often);
    at_once(exchanged);
    uint64_t sum = 0, all = (uint64_t)threads * often;
    for (int n = 0; n < threads; n++)
        sum += slot[n];
    memcpy(&got, room.bytes + 216, 8);
    number("exchanged", (long)(sum + got), (long)(all * (all - 1) / 2));
    at_once(spins);
    number("under a lock that spins", under_spin, (long)threads * (often / 4));
    fflush(stdout);
    return failed;
}
