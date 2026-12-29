// Locked instructions on operands that are not aligned: the reserve instructions trap on those (POWER8 user manual p. 45
// "alignment interrupt for the following conditions"), x86 does them whole.
#include "routine.h"

namespace p18 {

// Held by a locked instruction whose operand crosses 16 bytes. The runtime's, one for the program: each object that is
// translated has its own copy of these routines.
extern "C" u32 p18_across;

union quad {
    u8 byte[16];
    u64 part[2];                                     // as they lie in memory
};

// Puts `put` at `at` if `old` is there, whole; else gives in `old` what is there.
static bool swap(u64 at, quad &old, const quad &put) {
    // the even register of a pair has the bytes that come first in memory on a big host, the last on a little one
    constexpr u32 even = little_host ? 1 : 0;
    register u64 high asm("r8"), low asm("r9");
    register u64 put_high asm("r10") = put.part[even], put_low asm("r11") = put.part[1 - even];
    u64 other, t;
    asm volatile("1:\tlqarx 8,0,%[at]\n\t"
                 "xor %[o],8,%[eh]\n\txor %[t],9,%[el]\n\tor. %[o],%[o],%[t]\n\tbne- 3f\n"
                 "2:\tstqcx. 10,0,%[at]\n\tbne- 1b\n3:" P18_MAPPED("1b") P18_MAPPED("2b")
                 : "=&r"(high), "=&r"(low), [o] "=&r"(other), [t] "=&r"(t)
                 : [at] "r"(at), [eh] "r"(old.part[even]), [el] "r"(old.part[1 - even]), "r"(put_high), "r"(put_low)
                 : "cr0", "memory");
    old.part[even] = high;
    old.part[1 - even] = low;
    return other == 0;
}

static u64 changed(update how, u64 old, u64 value, u64 expected, u64 mask) {
    switch (how) {
    case update::add: return old + value;
    case update::bit_and: return old & value;
    case update::bit_or: return old | value;
    case update::bit_xor: return old ^ value;
    case update::negate: return 0 - old;
    case update::compare: return (old ^ expected) & mask ? old : value;
    case update::signed_max:
    case update::signed_min: {
        const u64 top = mask - (mask >> 1);
        return ((old ^ top) & mask) < ((value ^ top) & mask) == (how == update::signed_max) ? value : old;
    }
    case update::unsigned_max:
    case update::unsigned_min: return (old & mask) < (value & mask) == (how == update::unsigned_max) ? value : old;
    default: return value;
    }
}

static u64 number(const u8 *from, u32 bytes) {
    u64 v = 0;
    for (u32 k = 0; k < bytes; k++)
        v |= u64{from[k]} << 8 * k;
    return v;
}

// Writes the byte that is there again: faults when the page may not be written, and changes nothing.
static void probe(u64 at) {
    u64 v;
    asm volatile("1:\tlbarx %0,0,%1\n2:\tstbcx. %0,0,%1\n\tbne- 1b" P18_MAPPED("1b") P18_MAPPED("2b")
                 : "=&r"(v) : "r"(at) : "cr0", "memory");
}

// Where the runtime may stop the thread (state.h poll_page), the state being that before the instruction.
static void poll(const state *s) {
    u64 v;
    asm volatile("1:\tlbz %0,0(%1)" P18_MAPPED("1b") : "=r"(v) : "b"(s->poll_page) : "memory");
}

// frame::guest_update of `bytes` bytes, 2 to 8, at an address that is not a multiple of them. Inside 16 bytes it is whole
// for every other access. Across them it is whole only for other locked instructions that cross 16 bytes too.
// scratch[2] is the operand's address from before the test of both ends until it is written: the runtime leaves the right to
// write there (runtime/code.cpp `guard`), so that no fault comes between two of the bytes. scratch[3]: p18_across is held.
extern "C" u64 p18_update(state *s, u64 at, u64 bytes, u64 how, u64 value, u64 expected) {
    const u64 mask = ~u64{0} >> (64 - 8 * bytes);
    u32 first = at & 15, n = u32(bytes);
    u64 old;
    asm volatile("sync" : : : "memory");
    if (first + n <= 16) {
        quad seen{}, put;                            // the first turn finds out what is there
        do {
            put = seen;
            old = number(seen.byte + first, n);
            u64 v = changed(update(how), old, value, expected, mask);
            for (u32 k = 0; k < n; k++)
                put.byte[first + k] = u8(v >> 8 * k);
        } while (!swap(at - first, seen, put));
    } else {
        u8 there[8];
        s->scratch[2] = at;
        asm volatile("sync" : : : "memory");
        probe(at);                                   // both ends, before the lock is taken and anything is changed
        probe(at + n - 1);
        while (__atomic_exchange_n(&p18_across, 1, __ATOMIC_ACQUIRE))
            poll(s);
        s->scratch[3] = 1;
        asm volatile("" : : : "memory");
        for (u32 k = 0; k < n; k++)
            there[k] = load<u8>(at + k);
        old = number(there, n);
        u64 v = changed(update(how), old, value, expected, mask);
        for (u32 k = 0; k < n; k++)
            store<u8>(at + k, u8(v >> 8 * k));
        __atomic_store_n(&p18_across, 0, __ATOMIC_RELEASE);
        s->scratch[3] = 0;
        s->scratch[2] = 0;
    }
    asm volatile("sync" : : : "memory");
    return old;
}

}  // namespace p18
