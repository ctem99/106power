// What the translator (floats.cpp, vectors.cpp) and the routine that does an instruction by Arm's own rules (exact.cpp) agree on, and
// where FPCR and FPSR lie.
//
// FPCR is in state::fpcr, its bits outside the ordinary mode also in state::unusual, and FPSCR[RN] holds the same rounding. FPSR's flags lie in two places: a flag is up when state::fpsr has
// it OR the host's register has the one that means it: VX, ZX, OX, UX and XX of FPSCR for IOC, DZC, OFC, UFC and IXC, and SAT of
// VSCR for QC. IDC is only ever set in state::fpsr. So whoever enters guest code calls p18_arm64_enter_floats, and whoever wants the
// whole of FPSR p18_arm64_read_fpsr (a signal frame has its own host registers: p18_arm64_fpsr_of).
//
// The ordinary mode: no flush to zero, NaNs as they come, no exception that traps, half precision as IEEE has it; any rounding. In it
// POWER8's operation raises the flags Arm's raises: both look for a tiny result before rounding (ARM, shared pseudocode function
// FPRoundBase; Power ISA 2.07B, p. 157 of the PDF), and gives its result but for which of two NaNs it is. In every other mode
// each instruction that looks at FPCR is done by p18_arm64_exact, which does not touch the host's floating point.
#pragma once
#include "../decode/insn.h"

namespace p18::arm64 {

enum fpcr_bits : u64 {
    fpcr_fz16 = 1u << 19, fpcr_rounding = 3u << 22, fpcr_fz = 1u << 24, fpcr_dn = 1u << 25, fpcr_ahp = 1u << 26,
    fpcr_traps = 0x9F00,             // each 8 bits above its flag
    fpcr_unusual = fpcr_fz16 | fpcr_fz | fpcr_dn | fpcr_ahp | fpcr_traps,
    fpcr_kept = 0x07FF9F00,          // of all ones, by the presented processor
};
enum fpsr_bits : u64 {
    fpsr_ioc = 1, fpsr_dzc = 2, fpsr_ofc = 4, fpsr_ufc = 8, fpsr_ixc = 16, fpsr_idc = 128, fpsr_qc = 1u << 27,
    fpsr_kept = 0x0800009F,
};

namespace exact {

enum operation : u32 {
    // two numbers; `pairs`: neighbours of rn, then of rm; `across`: all lanes of rn
    add, sub, mul, div, max, min, max_number, min_number, negated_mul, mul_extended, difference, reciprocal_step, root_step,
    // fused: rd or ra, and the product
    fused, fused_long, complex_add, complex_fused,
    // comparisons: a mask, or the flags as the value returned
    equal, at_least, greater, absolute_at_least, absolute_greater, flags,
    // one number
    root, round_integral, round_32, round_64, reciprocal, reciprocal_root, reciprocal_exponent, convert, to_integer, from_integer, to_javascript,
    // integers that saturate, by lanes, and the estimates of integers
    shift_left, shift_left_rounded, doubled_high_add, doubled_high_subtract, reciprocal_integer, reciprocal_root_integer,
};

enum rounding : u32 { nearest_even, upward, downward, to_zero, nearest_away, to_odd, by_mode };          // the first four as RMode has them

// One instruction, as p18_arm64_exact gets it: a number of 64 bits.
struct request {
    operation op;
    u32 lane;                        // log2 of the bytes, of the narrow lanes where two widths meet
    u32 other = 0;                   // the same of a conversion's result or integer
    u32 rd = 0, rn = 0, rm = 0, ra = 0;
    u32 element = 0;                 // of rm, with by_element
    bool whole = false, scalar = false, by_element = false, upper = false, pairs = false, across = false;
    bool with_zero = false;          // the second number is 0; `turned`: it is the first one
    bool turned = false;
    bool negate_product = false, negate_addend = false;
    bool is_unsigned = false, general = false;           // general: the integer is in a general register
    bool loud = false;               // a quiet NaN raises invalid operation too
    rounding round = by_mode;
    u32 fraction_bits = 0, rotation = 0;
};

constexpr u64 pack(const request &r) {
    u64 v = 0;
    u32 at = 0;
    auto put = [&](u64 x, u32 bits) { v |= x << at, at += bits; };
    put(r.op, 6), put(r.lane, 2), put(r.other, 2), put(r.rd, 5), put(r.rn, 5), put(r.rm, 5), put(r.ra, 5), put(r.element, 3);
    const bool all[] = {r.whole, r.scalar, r.by_element, r.upper, r.pairs, r.across, r.with_zero, r.turned, r.negate_product, r.negate_addend, r.is_unsigned, r.general, r.loud};
    for (bool b : all)
        put(b, 1);
    put(r.round, 3), put(r.fraction_bits, 7), put(r.rotation, 2);
    return v;                        // 58 bits
}

constexpr request unpack(u64 v) {
    request r{};
    auto take = [&](u32 bits) {
        const u32 x = u32(v & ((1u << bits) - 1));
        v >>= bits;
        return x;
    };
    r.op = operation(take(6)), r.lane = take(2), r.other = take(2), r.rd = take(5), r.rn = take(5), r.rm = take(5), r.ra = take(5), r.element = take(3);
    bool *const all[] = {&r.whole, &r.scalar, &r.by_element, &r.upper, &r.pairs, &r.across, &r.with_zero, &r.turned, &r.negate_product, &r.negate_addend, &r.is_unsigned,
                         &r.general, &r.loud};
    for (bool *b : all)
        *b = take(1);
    r.round = rounding(take(3)), r.fraction_bits = take(7), r.rotation = take(2);
    return r;
}

}  // namespace exact

struct state;
extern "C" {
// Does the instruction on the registers in the state block. Gives what goes to a general register, or NZCV.
u64 p18_arm64_exact(state *, u64 request);
void p18_arm64_enter_floats(state *);                    // FPCR and FPSR from the state block to the host
void p18_arm64_write_fpcr(state *, u64);
void p18_arm64_write_fpsr(state *, u64);
u64 p18_arm64_read_fpsr(state *);
u64 p18_arm64_fpsr_of(u64 fpsr, u64 fpscr, u64 vscr);    // the last two as another thread or a signal frame has them
}

}  // namespace p18::arm64
