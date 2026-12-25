// SSE floating point: what the translator (lift/sse_fp.cpp) and its routines (routines/sse_fp.cpp) agree on.
//
// Where MXCSR lies. Its control bits are in state::mxcsr, and FPSCR[RN] holds the same rounding. Its six sticky flags lie in
// two places: a flag is up when state::mxcsr has it OR FPSCR has the one that means it (VX, ZX, OX, XX for IE, ZE, OE, PE).
// FPSCR has no DE, and its UX is not read, since POWER8 looks for tiny results before it rounds; those two are only ever set in
// state::mxcsr. So whoever enters guest code calls p18_mxcsr_enter, and whoever wants the whole MXCSR p18_mxcsr_leave (a
// signal frame has its own FPSCR: p18_mxcsr_of).
//
// The ordinary mode is all exceptions masked, FTZ and DAZ off. Code looks at it where a region begins and after what may
// change it, and does everything else, and what POWER8 does not do as x86 (a denormal operand, a new NaN, a tiny result), by
// p18_sse_exact and p18_sse_ordered. lift/chain.h says when a test for these may be left out.
#pragma once
#include "decode/insn.h"

namespace p18 {

enum mxcsr_bits : u64 {
    mxcsr_ie = 1, mxcsr_de = 2, mxcsr_ze = 4, mxcsr_oe = 8, mxcsr_ue = 0x10, mxcsr_pe = 0x20,
    mxcsr_flags = 0x3F,
    mxcsr_daz = 0x40,
    mxcsr_masks = 0x1F80,            // each 7 bits above its flag
    mxcsr_ftz = 0x8000,
    mxcsr_mode = mxcsr_daz | mxcsr_masks | mxcsr_ftz,
    mxcsr_ordinary = mxcsr_masks,    // of those, in the ordinary mode
    // A routine's word to the region that called it: the instruction ends with #XM. The region clears it.
    mxcsr_raise = u64{1} << 32,
};

// The operation, in the first argument of the routines; with sse_double for lanes of 64 bits, sse_scalar for the first
// lane alone, whose result then stands in all.
enum sse_operation : u64 {
    sse_add, sse_sub, sse_mul, sse_div, sse_sqrt,        // sqrt, rcp and rsqrt: of the second operand
    sse_min, sse_max, sse_rcp, sse_rsqrt,
    sse_compare = 16,                                    // to 23: x86's predicates 0 to 7
    sse_double = 32, sse_scalar = 64,
};

}  // namespace p18
