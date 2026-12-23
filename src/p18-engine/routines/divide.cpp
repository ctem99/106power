// The divide of 128 by 64 bits, which POWER8 has in no single instruction.
#include "routine.h"

namespace p18 {

// The quotient of upper:lower by d, where upper < d, so that it fits; the caller has the remainder by a multiplication.
// divdeu divides upper:0, divdu 0:lower, and the two remainders together hold d at most once more: the steps of Power ISA
// 2.07 PDF p. 104, "Unsigned long division". Not inlined: seldom needed, and LLVM would run its divides on the short way too.
extern "C" [[gnu::const, gnu::noinline]] u64 p18_divide(u64 upper, u64 lower, u64 d) {
    u64 q1 = __builtin_divdeu(upper, d), q2 = lower / d;
    u64 r2 = lower - q2 * d, r = r2 - q1 * d;            // the remainder of upper:0 is what 0 - q1 * d leaves in 64 bits
    return q1 + q2 + (r < r2 || r >= d);
}

}  // namespace p18
