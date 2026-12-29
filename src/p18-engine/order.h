// x86's order of guest accesses on POWER8, and the locked instructions: what the translator and the routines both know.
#pragma once
#include "insn.h"

namespace p18 {

// How plain loads and stores keep x86's order, for a whole program; a locked instruction and mfence have sync in each.
enum class order : u32 {
    barrier,              // lwsync where x86 orders two accesses and POWER8 would not
    barrier_strict,       // the same with sync between loads: all processors see the stores of others in one order
    sao,                  // nothing: every guest page is mapped with strong access order
};

// What a locked instruction makes of the number in memory and its operand. sub, sbb and dec add the negative one, not
// and btc are xor, bts is or, btr is and. The last four, the greater or less of the two, are arm64's.
enum class update : u64 { put, add, bit_and, bit_or, bit_xor, negate, compare, signed_max, signed_min, unsigned_max, unsigned_min };

}  // namespace p18
