// A whole instruction done by a routine: what the JIT has no code of its own for, and the rare cases of what it has. The code
// leaves the guest's state in the state block and gives the routine the instruction as it was decoded; the routine has the
// numbers done by those of routines/, so that a result is the same whoever asks for it.
#pragma once
#include "insn.h"
#include "state.h"

namespace p18 {

// It lies among the literals of the area (encode.h), as many operands of it as there are.
struct whole_instruction {
    u64 pc, next;            // its address and the one after it
    u64 x87_opcode;          // as fnstenv shows it, p. 218
    insn x;
};
constexpr u32 whole_words(u32 operands) {
    return u32((__builtin_offsetof(whole_instruction, x) + __builtin_offsetof(insn, operands) + operands * sizeof(operand) + 7) / 8);
}

// What the routine gives: 0, or the vector of the exception with its error code in the upper half; of an instruction that ends
// the region the address to go on at.
extern "C" u64 p18_jit_instruction(state *, const whole_instruction *);

u64 whole_x87(state &, const whole_instruction &);       // whole_x87.cpp

namespace whole {

enum : u64 { general_protection_fault = 13, floating_point_error = 16, simd_floating_point = 19 };

inline u64 cut(u64 v, u32 bits) { return bits >= 64 ? v : v & ((u64{1} << bits) - 1); }

inline u64 offset(const state &s, const whole_instruction &w, const operand &o) {
    u64 at = u64(o.value) + (o.reg == base_rip ? w.next : o.reg != no_register ? s.gpr[o.reg] : 0);
    if (o.index != no_register)
        at += s.gpr[o.index] * o.scale;
    return cut(at, w.x.address_size);
}
inline u64 base(const state &s, u32 segment) { return segment == seg_fs ? s.fs_base : segment == seg_gs ? s.gs_base : 0; }
inline u64 address(const state &s, const whole_instruction &w, const operand &o) { return base(s, o.segment) + offset(s, w, o); }

inline void set_flags(state &s, u64 word) {              // all six
    s.flag_kind = flags_plain;
    s.flag_bits = word;
}

}  // namespace whole
}  // namespace p18
