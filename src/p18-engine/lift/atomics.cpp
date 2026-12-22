// The family `atomics` of instructions.tsv: xchg with memory, which moves.cpp does; the rest is not made yet.
#include "lift.h"

namespace p18 {

outcome lift_atomics(frame &f, const insn &i) {
    return i.op == op_xchg ? lift_moves(f, i) : outcome::not_translated;
}

}  // namespace p18
