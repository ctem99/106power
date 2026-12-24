// What the routines of the x87 are given and give back; lift/x87.cpp and routines/x87.cpp have it from here.
//
// A register is two numbers: the significand, and sign and exponent in 16 bits. A routine gets them and `words`, and gives
// one number of 128 bits: the significand below, above it the sign and exponent and what the instruction makes of the
// status word. Nothing here touches the state block but p18_x87_save and p18_x87_restore.
#pragma once
#include "insn.h"

namespace p18 {

enum x87_status_bit : u64 {
    x87_ie = 1, x87_de = 2, x87_ze = 4, x87_oe = 8, x87_ue = 16, x87_pe = 32, x87_sf = 64, x87_es = 128,
    x87_c0 = 0x100, x87_c1 = 0x200, x87_c2 = 0x400, x87_c3 = 0x4000, x87_busy = 0x8000,
    x87_conditions = x87_c0 | x87_c1 | x87_c2 | x87_c3,
};

// `words`: the control word in bits 0-15, the status word in 16-31, and these
enum x87_words : u32 {
    in_status = 16,
    in_underflow = 32,    // a source register is empty
    in_overflow = 33,     // the register to be pushed into is not empty
    in_keep_c1 = 34,      // C1 stays as it is but for a stack fault
    in_denormal = 35,     // the operand was a denormal number of 32 or 64 bits in memory
    in_quiet = 36,        // a compare that takes a QNaN without an exception
};

// the upper 64 bits of what a routine gives: sign and exponent in bits 0-15, the new status word in 16-31, and these
enum x87_given : u32 {
    out_status = 16,
    out_nothing = 32,     // an exception that is not masked: nothing is stored, pushed or popped
    out_relation = 40,    // of a compare: CF, PF and ZF at their places in EFLAGS
};

constexpr u64 x87_initial_control = 0x37F;

}  // namespace p18
