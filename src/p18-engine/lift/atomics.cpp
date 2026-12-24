// The family `atomics` of instructions.tsv: xadd, cmpxchg, cmpxchg8b, cmpxchg16b, the fences, xchg with memory, and every
// instruction with a lock prefix. Those another family has without the prefix are done there, by guest_update where they
// have it. Page numbers are those of the PDF of Intel's combined manual, 325462.
#include "lift.h"

namespace p18 {

using llvm::Value;

namespace {

// Writes an operand that is a register only when `when` is true: else all 64 bits stay, those above 32 too.
void write_if(frame &f, Value *when, const operand &o, Value *v) {
    Value *before = f.gpr(o.reg);
    f.write(o, v);
    f.set_gpr(o.reg, f.ir.CreateSelect(when, f.gpr(o.reg), before));
}

outcome add_and_exchange(frame &f, const insn &i) {
    const operand &to = i.operands[0], &from = i.operands[1];
    const bool lock = i.prefixes & prefix_lock;
    Value *at = to.kind == memory ? f.address(to) : nullptr, *b = f.read(from);
    Value *a = lock ? f.guest_update(at, update::add, b) : at ? f.guest_load(at, to.size) : f.read(to);
    Value *sum = f.ir.CreateAdd(a, b);
    if (at && !lock)
        f.guest_store(at, sum);
    f.write(from, a);
    if (!at)
        f.write(to, sum);                                // last: of one register twice the sum stays, p. 2860
    f.set_flags_add(a, b, sum);
    return outcome::translated;
}

// Memory is written whatever the outcome, p. 899: "the destination operand receives a write cycle".
outcome compare_and_exchange(frame &f, const insn &i) {
    const operand &to = i.operands[0], &from = i.operands[1];
    llvm::IRBuilder<> &ir = f.ir;
    const bool lock = i.prefixes & prefix_lock;
    const operand accumulator{.kind = p18::gpr, .reg = 0, .index = 0, .scale = 0, .segment = 0, .high = 0, .size = to.size, .value = 0};
    Value *at = to.kind == memory ? f.address(to) : nullptr, *expected = f.read(accumulator), *v = f.read(from);
    Value *old = lock ? f.guest_update(at, update::compare, v, expected) : at ? f.guest_load(at, to.size) : f.read(to);
    Value *same = ir.CreateICmpEQ(old, expected);
    if (at && !lock)
        f.guest_store(at, ir.CreateSelect(same, v, old));
    if (!at)
        write_if(f, same, to, v);
    write_if(f, ir.CreateNot(same), accumulator, old);
    f.set_flags_sub(expected, old, ir.CreateSub(expected, old));
    return outcome::translated;
}

// cmpxchg8b and cmpxchg16b, p. 900: rDX:rAX with memory, rCX:rBX goes in; ZF alone changes.
outcome compare_pair(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    llvm::IRBuilder<> &ir = f.ir;
    Value *at = f.address(to), *same, *low, *high;
    if (i.op == op_cmpxchg16b) {                         // the locked form without the prefix too: nobody writes that one
        f.trap_if(ir.CreateNot(f.test_aligned(at, 16)), 13);
        auto pair = [&](u32 l, u32 h) {
            return f.insert(f.insert(llvm::PoisonValue::get(llvm::FixedVectorType::get(ir.getInt64Ty(), 2)), f.gpr(l), 0), f.gpr(h), 1);
        };
        Value *old = f.guest_compare_128(at, pair(3, 1), pair(0, 2));
        low = f.extract(old, 0);
        high = f.extract(old, 1);
        same = ir.CreateAnd(ir.CreateICmpEQ(low, f.gpr(0)), ir.CreateICmpEQ(high, f.gpr(2)));
    } else {
        auto pair = [&](u32 l, u32 h) {
            return ir.CreateOr(ir.CreateZExt(f.gpr(l, 32), ir.getInt64Ty()), ir.CreateShl(f.gpr(h), 32));
        };
        Value *expected = pair(0, 2), *v = pair(3, 1), *old;
        if (i.prefixes & prefix_lock) {
            old = f.guest_update(at, update::compare, v, expected);
            same = ir.CreateICmpEQ(old, expected);
        } else {
            old = f.guest_load(at, 64);
            same = ir.CreateICmpEQ(old, expected);
            f.guest_store(at, ir.CreateSelect(same, v, old));
        }
        low = ir.CreateAnd(old, f.number(64, 0xFFFFFFFF));
        high = ir.CreateLShr(old, 32);
    }
    f.set_gpr(0, ir.CreateSelect(same, f.gpr(0), low));
    f.set_gpr(2, ir.CreateSelect(same, f.gpr(2), high));
    f.set_flag(flag::zf, same);
    return outcome::translated;
}

}  // namespace

outcome lift_atomics(frame &f, const insn &i) {
    switch (i.op) {
    case op_xadd:
        return add_and_exchange(f, i);
    case op_cmpxchg:
        return compare_and_exchange(f, i);
    case op_cmpxchg8b:
    case op_cmpxchg16b:
        return compare_pair(f, i);
    case op_xchg:
        return lift_moves(f, i);
    case op_bts:
    case op_btr:
    case op_btc:
        return lift_shifts(f, i);
    case op_mfence:
        f.guest_fence();
        return outcome::translated;
    case op_lfence:                                      // loads are in order already, and so are stores: those x86 leaves
    case op_sfence:                                      // free, the non-temporal ones, are written as plain ones
        return outcome::translated;
    default:                                             // add, adc, sub, sbb, and, or, xor, inc, dec, neg, not
        return i.prefixes & prefix_lock ? lift_arithmetic(f, i) : outcome::not_translated;
    }
}

}  // namespace p18
