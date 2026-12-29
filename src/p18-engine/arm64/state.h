// The state block of a thread that runs arm64 code: the engine's fields lie where ../state.h has them, the guest's follow. At every
// region boundary the whole guest state is in it; inside a region it is what the fault map says. Numbers are in the host's byte
// order, and the layout is the same whatever that order is.
#pragma once
#include "../state.h"

namespace p18::arm64 {

// Whose flags `flag_bits`, `flag_result` and `flag_operand` hold: flag_kind = kind | size in bits << 8. The two numbers may hold
// anything above their size.
enum flag_kind : u64 {
    flags_plain,          // flag_bits has all four, at their places in NZCV
    flags_add,            // result = a + operand + carry; the carry that went in is bit 0 of flag_bits
    flags_sub,            // result = a - operand - borrow; the borrow that went in is bit 0 of flag_bits. C is 1 without a borrow
    flags_result,         // N and Z by the result; C and V are 0
    flags_floats,         // of a compare of two floating-point numbers, whose bits are result and operand
};
enum flag_place : u64 { at_v = 28, at_c = 29, at_z = 30, at_n = 31 };      // ARM C5.2, NZCV

struct state {
    // the engine's own: ../state.h
    u64 lookup, poll_page, host_stack_limit, scratch[4], alone;
    // the guest's
    u64 x[32];            // 31 is the stack pointer
    u64 pc;               // set before a trap or a call of a routine: the instruction. A region returns where to go on
    u64 flag_kind, flag_result, flag_operand, flag_bits;
    u64 exclusive;        // what a load exclusive has marked: address | log2 of the bytes + 1, from bit 56 on; 0: nothing. The
                          // reservation is the host's; it says nothing of the address and size (Power ISA 2.07B, stdcx.)
    u64 tpidr, tpidrro;   // the thread's own registers, the second for reading only
    u64 fpcr, fpsr;       // exact.h says what of FPSR lies elsewhere
    u64 dit, ssbs;        // PSTATE's bits, at their places; nothing here depends on them
    u64 unusual;          // the bits of fpcr that make its mode another than the ordinary one: 0 in that
    alignas(16) u64 v[32][2];                 // the low half first
};
static_assert(__builtin_offsetof(state, lookup) == __builtin_offsetof(p18::state, lookup) &&
              __builtin_offsetof(state, poll_page) == __builtin_offsetof(p18::state, poll_page) &&
              __builtin_offsetof(state, host_stack_limit) == __builtin_offsetof(p18::state, host_stack_limit) &&
              __builtin_offsetof(state, scratch) == __builtin_offsetof(p18::state, scratch) &&
              __builtin_offsetof(state, alone) == __builtin_offsetof(p18::state, alone));
static_assert(sizeof(state) == 0x40 + 45 * 8 + 8 + 512 && __builtin_offsetof(state, v) % 16 == 0);

// Exceptions, as p18_arm64_trap gets them: what an arm64 Linux makes a signal of.
enum class trap : u64 { undefined, breakpoint, alignment, floating };         // floating: `number` has the flags, at their places in FPSR

extern "C" {
// Routines (routines.cpp)
u64 p18_arm64_flags(u64 kind, u64 result, u64 operand, u64 bits);          // NZCV of a flag record
// The runtime's. Each comes with state::pc on the instruction and gives the address to go on at.
u64 p18_arm64_trap(state *, u64 what, u64 number);
u64 p18_arm64_syscall(state *, u64 number);                                // pc is behind svc
}

}  // namespace p18::arm64
