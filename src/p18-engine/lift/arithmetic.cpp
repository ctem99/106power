// The family `arithmetic` of instructions.tsv: add, adc, sub, sbb, cmp, inc, dec, neg, and, or, xor, not, test, lahf,
// sahf, clc, stc, cmc, pushfq, popfq and the two of 16 bits. Page numbers are those of the PDF of Intel's combined
// manual, 325462.
#include "lift.h"

namespace p18 {

using llvm::Value;

enum : u64 {
    status_byte = 1u << at_cf | 1u << at_pf | 1u << at_af | 1u << at_zf | 1u << at_sf,       // what lahf and sahf move
    always_1 = 1u << 1,
    not_pushed = 1u << 16 | 1u << 17,                    // RF and VM are 0 in what is pushed, p. 1817
    // what a program's popf changes, p. 1697 (CPL 3, IOPL below it): not IF, IOPL, VIF, VIP; AC and ID only at 64 bits
    popped_16 = six_flags | 1u << 8 | 1u << 10 | 1u << 14,                                   // TF, DF, NT
    popped_64 = popped_16 | 1u << 18 | 1u << 21,
};

static outcome push_flags(frame &f, const insn &i) {
    llvm::IRBuilder<> &ir = f.ir;
    Value *v = ir.CreateAnd(f.eflags(), f.number(64, ~u64{not_pushed})), *sp = f.moved_sp(f.sp(), -s64{i.size} / 8);
    f.guest_store(sp, ir.CreateTrunc(v, ir.getIntNTy(i.size)));
    f.set_sp(sp);
    return outcome::translated;
}

static outcome pop_flags(frame &f, const insn &i) {
    Value *v = f.guest_load(f.sp(), i.size);
    f.set_sp(f.moved_sp(f.sp(), i.size / 8));
    f.set_eflags(f.ir.CreateZExt(v, f.ir.getInt64Ty()), i.size == 16 ? popped_16 : popped_64);
    return outcome::translated;
}

// With lock: changes memory by `b` and gives the number that was there. adc and sbb have the carry in `b` already.
static Value *locked(frame &f, const insn &i, Value *b) {
    Value *at = f.address(i.operands[0]);
    switch (i.op) {
    case op_add: case op_adc: case op_inc: return f.guest_update(at, update::add, b);
    case op_sub: case op_sbb: case op_dec: return f.guest_update(at, update::add, f.ir.CreateNeg(b));
    case op_and: return f.guest_update(at, update::bit_and, b);
    case op_or: return f.guest_update(at, update::bit_or, b);
    case op_neg: return f.guest_update(at, update::negate, b);
    default: return f.guest_update(at, update::bit_xor, b);      // xor, not
    }
}

// Two operands. The result is stored before the flags are set: a fault in the store shows the old ones.
static outcome two_operands(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    llvm::IRBuilder<> &ir = f.ir;
    const bool lock = i.prefixes & prefix_lock;
    Value *a = lock ? nullptr : f.read(to), *b = f.read(i.operands[1], to.size);
    Value *carry = i.op == op_adc || i.op == op_sbb ? f.read_flag(flag::cf) : nullptr, *result;
    if (lock)
        a = locked(f, i, carry ? ir.CreateAdd(b, ir.CreateZExt(carry, b->getType())) : b);
    switch (i.op) {
    case op_add:
    case op_adc:
        result = ir.CreateAdd(a, b);
        if (carry)
            result = ir.CreateAdd(result, ir.CreateZExt(carry, a->getType()));
        break;
    case op_sub:
    case op_sbb:
    case op_cmp:
        result = ir.CreateSub(a, b);
        if (carry)
            result = ir.CreateSub(result, ir.CreateZExt(carry, a->getType()));
        break;
    case op_or:
        result = ir.CreateOr(a, b);
        break;
    case op_xor:
        result = ir.CreateXor(a, b);
        break;
    default:                                             // and, test
        result = ir.CreateAnd(a, b);
    }
    if (i.op != op_cmp && i.op != op_test && !lock)
        f.write(to, result);
    if (i.op == op_add || i.op == op_adc)
        f.set_flags_add(a, b, result, carry);
    else if (i.op == op_sub || i.op == op_sbb || i.op == op_cmp)
        f.set_flags_sub(a, b, result, carry);
    else
        f.set_flags_logic(result);                       // AF is undefined (p. 2011 for test): every captured processor gives 0
    return outcome::translated;
}

static outcome one_operand(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    llvm::IRBuilder<> &ir = f.ir;
    const bool lock = i.prefixes & prefix_lock;
    Value *a = lock ? locked(f, i, f.number(to.size, i.op == op_not ? ~u64{0} : 1)) : f.read(to);
    if (i.op == op_not) {                                // changes no flag
        if (!lock)
            f.write(to, ir.CreateNot(a));
        return outcome::translated;
    }
    if (i.op == op_neg) {
        Value *zero = f.number(to.size, 0), *result = ir.CreateSub(zero, a);
        if (!lock)
            f.write(to, result);
        f.set_flags_sub(zero, a, result);
        return outcome::translated;
    }
    // inc and dec keep CF. A carry into bit 4 leaves the low four bits 0, a borrow leaves them all 1; the sign turns over
    // only from the largest number to the smallest, or back.
    bool up = i.op == op_inc;
    Value *result = ir.CreateAdd(a, f.number(to.size, up ? 1 : ~u64{0}));
    llvm::APInt smallest = llvm::APInt::getSignedMinValue(to.size);
    if (!lock)
        f.write(to, result);
    f.set_flags_result(result, nullptr, ir.CreateICmpEQ(ir.CreateTrunc(result, ir.getIntNTy(4)), f.number(4, up ? 0 : 15)),
                       ir.CreateICmpEQ(result, ir.getInt(up ? smallest : ~smallest)));
    return outcome::translated;
}

outcome lift_arithmetic(frame &f, const insn &i) {
    llvm::IRBuilder<> &ir = f.ir;
    switch (i.op) {
    case op_add: case op_adc: case op_sub: case op_sbb: case op_cmp: case op_and: case op_or: case op_xor: case op_test:
        return two_operands(f, i);
    case op_inc: case op_dec: case op_neg: case op_not:
        return one_operand(f, i);
    case op_lahf:
        f.set_gpr(0, ir.CreateTrunc(ir.CreateOr(ir.CreateAnd(f.eflags(), f.number(64, status_byte)), f.number(64, always_1)),
                                    ir.getInt8Ty()), true);
        return outcome::translated;
    case op_sahf:                                        // OF stays
        f.set_eflags(ir.CreateZExt(f.gpr(0, 8, true), ir.getInt64Ty()), status_byte);
        return outcome::translated;
    case op_clc:
        f.set_flag(flag::cf, ir.getFalse());
        return outcome::translated;
    case op_stc:
        f.set_flag(flag::cf, ir.getTrue());
        return outcome::translated;
    case op_cmc:
        f.set_flag(flag::cf, ir.CreateNot(f.read_flag(flag::cf)));
        return outcome::translated;
    case op_pushfw:
    case op_pushfq:
        return push_flags(f, i);
    case op_popfw:
    case op_popfq:
        return pop_flags(f, i);
    default:                                             // pushfd, popfd: 32-bit programs only
        return outcome::not_translated;
    }
}

}  // namespace p18
