// Locked instructions on operands that are not aligned: the reserve instructions trap on those (POWER8 user manual p. 45
// "alignment interrupt for the following conditions"), x86 does them whole.
#include "routine.h"

namespace p18 {

// Held by a locked instruction whose operand crosses 16 bytes. The runtime's, one for the program: each object that is
// translated has its own copy of these routines.
extern "C" u32 p18_across;

// lqarx and stqcx. on the 16 bytes at `at`: puts bytes `first` to `first` + `bytes` - 1, memory's order, and gives the old.
static void exchange_inside(u64 at, u32 first, u32 bytes, const u8 *in, u8 *out) {
    union quad {
        u8 byte[16];
        u64 part[2];                                 // as they lie in memory
    } old, mask{}, put{};
    for (u32 k = 0; k < bytes; k++) {
        mask.byte[first + k] = 0xFF;
        put.byte[first + k] = in[k];
    }
    // the even register of the pair has the bytes that come first in memory on a big host, the last on a little one
    constexpr u32 even = little_host ? 1 : 0;
    register u64 high asm("r8"), low asm("r9");
    u64 h, l;
    asm volatile("1:\tlqarx 8,0,%[at]\n\t"
                 "mr %[h],8\n\tmr %[l],9\n\t"
                 "andc 8,8,%[mh]\n\tandc 9,9,%[ml]\n\t"
                 "or 8,8,%[ph]\n\tor 9,9,%[pl]\n"
                 "2:\tstqcx. 8,0,%[at]\n\tbne- 1b" P18_MAPPED("1b") P18_MAPPED("2b")
                 : "=&r"(high), "=&r"(low), [h] "=&r"(h), [l] "=&r"(l)
                 : [at] "r"(at), [mh] "r"(mask.part[even]), [ml] "r"(mask.part[1 - even]), [ph] "r"(put.part[even]),
                   [pl] "r"(put.part[1 - even])
                 : "cr0", "memory");
    old.part[even] = h;
    old.part[1 - even] = l;
    for (u32 k = 0; k < bytes; k++)
        out[k] = old.byte[first + k];
}

// Writes the byte that is there again: faults when the page may not be written, and changes nothing.
static void probe(u64 at) {
    u64 v;
    asm volatile("1:\tlbarx %0,0,%1\n2:\tstbcx. %0,0,%1\n\tbne- 1b" P18_MAPPED("1b") P18_MAPPED("2b")
                 : "=&r"(v) : "r"(at) : "cr0", "memory");
}

// xchg of `bytes` bytes at an address that is not a multiple of them. Across 16 bytes it is whole for other locked
// instructions that are not aligned either, not for plain accesses to the same bytes.
extern "C" u64 p18_exchange(state *, u64 at, u64 value, u64 bytes) {
    u8 in[8], out[8];
    for (u32 k = 0; k < bytes; k++)
        in[k] = u8(value >> 8 * k);
    asm volatile("sync" : : : "memory");
    u32 first = at & 15;
    if (first + bytes <= 16) {
        exchange_inside(at - first, first, u32(bytes), in, out);
    } else {
        probe(at);                                   // both ends, before the lock is taken and anything is changed
        probe(at + bytes - 1);
        while (__atomic_exchange_n(&p18_across, 1, __ATOMIC_ACQUIRE))
            ;
        for (u32 k = 0; k < bytes; k++)
            out[k] = load<u8>(at + k);
        for (u32 k = 0; k < bytes; k++)
            store<u8>(at + k, in[k]);
        __atomic_store_n(&p18_across, 0, __ATOMIC_RELEASE);
    }
    asm volatile("sync" : : : "memory");
    u64 old = 0;
    for (u32 k = 0; k < bytes; k++)
        old |= u64{out[k]} << 8 * k;
    return old;
}

}  // namespace p18
