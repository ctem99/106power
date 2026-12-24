// SSE conversions: what the translator (lift/sse_cvt.cpp) and its routine (routines/sse_cvt.cpp) agree on. MXCSR: sse_fp.h.
#pragma once
#include "sse_fp.h"

namespace p18 {

// The conversion, in the first argument of the routine. A lane is 32 bits wide where `double` is not said. When only one of the
// two sides is that narrow, its lanes are the upper halves of the 64-bit lanes, as POWER8's own conversions have them.
enum sse_conversion : u64 {
    cvt_from_double = 1, cvt_from_integer = 2,           // both: from 64-bit integers
    cvt_to_double = 4, cvt_to_integer = 8,
    cvt_truncate = 16,                                   // to integers: toward zero, whatever MXCSR says
    cvt_scalar = 32,                                     // the first lane alone; its result then stands in all
};

}  // namespace p18
