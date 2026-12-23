// The family `muldiv` of instructions.tsv: mul, imul, div, idiv. Page numbers are those of the PDF of Intel's combined
// manual, 325462, and with "ISA" of IBM's Power ISA 2.07.
//
// Flags the manual leaves undefined: SF, ZF, AF and PF of mul and imul (p. 1430, 1157) are 0, since the captured
// processors differ and keeping the old ones, as the i7-920 does, would keep what made them alive. div and idiv (p. 969,
// 1154) leave all six as they were, which costs nothing.
//
// A POWER8 divide raises nothing: of a divisor of 0 and of a quotient that does not fit its result is undefined (ISA p. 104,
// 107). Both are tested for before anything is written, and give x86's #DE.
#include "lift.h"

namespace p18 {

using llvm::Value;

namespace {

enum : u32 { rax = 0, rdx = 2, divide_error = 0 };

Value *half(frame &f, Value *v, bool upper) {
    const u32 bits = v->getType()->getIntegerBitWidth() / 2;
    return f.ir.CreateTrunc(upper ? f.ir.CreateLShr(v, bits) : v, f.ir.getIntNTy(bits));
}

// `upper` before `lower`, twice as wide
Value *joined(frame &f, Value *upper, Value *lower) {
    const u32 bits = lower->getType()->getIntegerBitWidth();
    llvm::Type *type = f.ir.getIntNTy(2 * bits);
    return f.ir.CreateOr(f.ir.CreateShl(f.ir.CreateZExt(upper, type), bits), f.ir.CreateZExt(lower, type));
}

outcome multiply(frame &f, const insn &i) {
    const operand &first = i.operands[0];
    const u32 size = first.size;
    llvm::IRBuilder<> &ir = f.ir;
    llvm::Type *twice = ir.getIntNTy(2 * size);
    const bool one = i.count == 1, sign = i.op == op_imul;       // one operand: by rAX, the product in rDX:rAX or AX
    Value *a = one ? f.gpr(rax, size) : f.read(i.operands[i.count - 2]), *b = f.read(i.operands[i.count - 1], size);
    Value *product = sign ? ir.CreateMul(ir.CreateSExt(a, twice), ir.CreateSExt(b, twice)) : ir.CreateMul(ir.CreateZExt(a, twice), ir.CreateZExt(b, twice));
    Value *lower = half(f, product, false), *upper = half(f, product, true);
    if (!one) {
        f.write(first, lower);
    } else if (size == 8) {
        f.set_gpr(rax, product);
    } else {
        f.set_gpr(rax, lower);
        f.set_gpr(rdx, upper);
    }
    // CF and OF: the upper half says something the lower one does not, p. 1430, 1157
    Value *more = ir.CreateICmpNE(upper, sign ? ir.CreateAShr(lower, size - 1) : f.number(size, 0));
    f.set_eflags(ir.CreateSelect(more, f.number(64, 1u << at_cf | 1u << at_of), f.number(64, 0)), six_flags);
    return outcome::translated;
}

struct divided {
    Value *quotient, *remainder;
};

// What two ways that end in `one_end` and `other_end` give, in the block both have gone to.
Value *either(frame &f, Value *one, llvm::BasicBlock *one_end, Value *other, llvm::BasicBlock *other_end) {
    llvm::PHINode *v = f.ir.CreatePHI(one->getType(), 2);
    v->addIncoming(one, one_end);
    v->addIncoming(other, other_end);
    return v;
}

// upper:lower by d, 128 by 64 bits, where upper < d, so that the quotient fits.
divided divide_long(frame &f, Value *upper, Value *lower, Value *d) {
    Value *q = f.call("p18_divide", f.ir.getInt64Ty(), {upper, lower, d});
    return {q, f.ir.CreateSub(lower, f.ir.CreateMul(q, d))};
}

// Unsigned, 128 by 64 bits. Most programs clear RDX before: then one divide does it, and where the region shows it no other
// is made.
divided divide_64(frame &f, Value *upper, Value *lower, Value *d) {
    llvm::IRBuilder<> &ir = f.ir;
    f.trap_if(ir.CreateICmpUGE(upper, d), divide_error);         // d is 0, or the quotient is 2^64 or more
    llvm::BasicBlock *brief = f.new_block(), *full = f.new_block(), *after = f.new_block();
    ir.CreateCondBr(ir.CreateICmpEQ(upper, f.number(64, 0)), brief, full);
    ir.SetInsertPoint(brief);
    Value *q = ir.CreateUDiv(lower, d), *r = ir.CreateSub(lower, ir.CreateMul(q, d));
    ir.CreateBr(after);
    ir.SetInsertPoint(full);
    divided l = divide_long(f, upper, lower, d);
    ir.CreateBr(after);
    ir.SetInsertPoint(after);
    return {either(f, q, brief, l.quotient, full), either(f, r, brief, l.remainder, full)};
}

// Signed, 128 by 64 bits; the brief way is that of a dividend that cqo made.
divided divide_signed_64(frame &f, Value *upper, Value *lower, Value *d) {
    llvm::IRBuilder<> &ir = f.ir;
    Value *zero = f.number(64, 0);
    llvm::BasicBlock *brief = f.new_block(), *full = f.new_block(), *after = f.new_block();
    ir.CreateCondBr(ir.CreateICmpEQ(upper, ir.CreateAShr(lower, 63)), brief, full);
    ir.SetInsertPoint(brief);                            // -2^63 by -1 alone does not fit
    Value *lowest = ir.CreateAnd(ir.CreateICmpEQ(lower, f.number(64, u64{1} << 63)), ir.CreateICmpEQ(d, f.number(64, ~u64{0})));
    f.trap_if(ir.CreateOr(ir.CreateICmpEQ(d, zero), lowest), divide_error);
    Value *q = ir.CreateSDiv(lower, d), *r = ir.CreateSub(lower, ir.CreateMul(q, d));
    llvm::BasicBlock *brief_end = ir.GetInsertBlock();
    ir.CreateBr(after);

    ir.SetInsertPoint(full);                             // without the signs, which come back at the end
    Value *whole = joined(f, upper, lower), *minus = ir.CreateICmpSLT(upper, zero), *d_minus = ir.CreateICmpSLT(d, zero);
    Value *turned = ir.CreateXor(minus, d_minus);
    whole = ir.CreateSelect(minus, ir.CreateNeg(whole), whole);
    Value *size = ir.CreateSelect(d_minus, ir.CreateNeg(d), d), *whole_upper = half(f, whole, true);
    f.trap_if(ir.CreateICmpUGE(whole_upper, size), divide_error);        // 2^64 or more, or d is 0
    divided l = divide_long(f, whole_upper, half(f, whole, false), size);
    // up to 2^63 - 1, or down to -2^63
    f.trap_if(ir.CreateICmpUGT(l.quotient, ir.CreateAdd(f.number(64, ~u64{0} >> 1), ir.CreateZExt(turned, ir.getInt64Ty()))), divide_error);
    Value *long_q = ir.CreateSelect(turned, ir.CreateNeg(l.quotient), l.quotient);
    Value *long_r = ir.CreateSelect(minus, ir.CreateNeg(l.remainder), l.remainder);      // "truncated [...] towards 0", p. 1152
    llvm::BasicBlock *full_end = ir.GetInsertBlock();
    ir.CreateBr(after);
    ir.SetInsertPoint(after);
    return {either(f, q, brief_end, long_q, full_end), either(f, r, brief_end, long_r, full_end)};
}

// A dividend of up to 64 bits, twice the divisor's: one divide in a register that holds it.
divided divide_short(frame &f, Value *dividend, Value *d, bool sign) {
    llvm::IRBuilder<> &ir = f.ir;
    llvm::Type *narrow = d->getType(), *type = dividend->getType();
    const u32 size = narrow->getIntegerBitWidth();
    Value *upper = half(f, dividend, true), *by, *q;
    if (!sign) {
        f.trap_if(ir.CreateICmpUGE(upper, d), divide_error);         // d is 0, or the quotient too large
        by = ir.CreateZExt(d, type);
        q = ir.CreateUDiv(dividend, by);
    } else {
        // Where the upper half is the lowest number of its size no divisor makes the quotient fit, and the one dividend
        // whose quotient by -1 does not fit `type` either is among those.
        Value *lowest = ir.CreateICmpEQ(upper, f.number(size, u64{1} << (size - 1)));
        f.trap_if(ir.CreateOr(ir.CreateICmpEQ(d, f.number(size, 0)), lowest), divide_error);
        by = ir.CreateSExt(d, type);
        q = ir.CreateSDiv(dividend, by);
        f.trap_if(ir.CreateICmpNE(q, ir.CreateSExt(ir.CreateTrunc(q, narrow), type)), divide_error);
    }
    return {ir.CreateTrunc(q, narrow), ir.CreateTrunc(ir.CreateSub(dividend, ir.CreateMul(q, by)), narrow)};
}

// rDX:rAX, or AX, by the operand: the quotient in rAX or AL, the remainder in rDX or AH.
outcome divide(frame &f, const insn &i) {
    const u32 size = i.operands[0].size;
    const bool sign = i.op == op_idiv;
    Value *d = f.read(i.operands[0]);
    if (size == 8) {
        divided v = divide_short(f, f.gpr(rax, 16), d, sign);
        f.set_gpr(rax, joined(f, v.remainder, v.quotient));
        return outcome::translated;
    }
    Value *upper = f.gpr(rdx, size), *lower = f.gpr(rax, size);
    divided v = size < 64 ? divide_short(f, joined(f, upper, lower), d, sign)
                : sign    ? divide_signed_64(f, upper, lower, d)
                          : divide_64(f, upper, lower, d);
    f.set_gpr(rax, v.quotient);
    f.set_gpr(rdx, v.remainder);
    return outcome::translated;
}

}  // namespace

outcome lift_muldiv(frame &f, const insn &i) {
    switch (i.op) {
    case op_mul: case op_imul:
        return multiply(f, i);
    case op_div: case op_idiv:
        return divide(f, i);
    default:
        return outcome::not_translated;
    }
}

}  // namespace p18
