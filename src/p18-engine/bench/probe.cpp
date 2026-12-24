// Instructions of other families, done here only to hold what the frame offers them against the test bench: the flag
// calls and the record at a boundary (add, adc, sub, sbb, cmp, and, inc, stc), conditions and control (jcc, jmp,
// call, ret, ud2), XMM registers in memory and in lanes (movdqu, movdqa, paddd, paddw, pshufd, punpcklbw, movd, movq,
// pextrw), fields of the state block at a computed offset (fxch). Not the engine's own: those are in src/p18-engine/lift/.
#include "lift.h"

using namespace p18;
using llvm::Value;

static Value *xmm_or_memory(frame &f, const operand &o) {
    return o.kind == xmm_register ? f.xmm(o.reg) : f.guest_load(f.address(o), 128);
}

static outcome arithmetic(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    llvm::IRBuilder<> &ir = f.ir;
    Value *a = f.read(to), *b = i.op == op_inc ? f.number(to.size, 1) : f.read(i.operands[1], to.size), *result;
    Value *in = f.read_flag(flag::cf), *wide_in = ir.CreateZExt(in, a->getType());
    switch (i.op) {
    case op_add:
    case op_adc:
    case op_inc:
        result = ir.CreateAdd(a, b);
        if (i.op == op_adc)
            result = ir.CreateAdd(result, wide_in);
        break;
    case op_sub:
    case op_sbb:
    case op_cmp:
        result = ir.CreateSub(a, b);
        if (i.op == op_sbb)
            result = ir.CreateSub(result, wide_in);
        break;
    default:
        result = ir.CreateAnd(a, b);
    }
    if (i.op != op_cmp)
        f.write(to, result);
    if (i.op == op_add || i.op == op_adc) {
        f.set_flags_add(a, b, result, i.op == op_adc ? in : nullptr);
    } else if (i.op == op_sub || i.op == op_cmp || i.op == op_sbb) {
        f.set_flags_sub(a, b, result, i.op == op_sbb ? in : nullptr);
    } else if (i.op == op_inc) {
        Value *low = ir.CreateTrunc(result, ir.getIntNTy(4)), *top = llvm::ConstantInt::get(a->getType(), llvm::APInt::getSignedMinValue(to.size));
        f.set_flags_result(result, nullptr, ir.CreateICmpEQ(low, f.number(4, 0)), ir.CreateICmpEQ(result, top));
    } else {
        f.set_flags_logic(result);
    }
    return outcome::translated;
}

outcome probe(frame &f, const insn &i) {
    const operand &to = i.operands[0], &from = i.operands[1];
    llvm::IRBuilder<> &ir = f.ir;
    if (i.prefixes & prefix_lock)
        return outcome::not_translated;
    if (i.op >= op_jo && i.op <= op_jg) {
        f.branch(f.condition(i.op - op_jo), f.next + u64(to.value));
        return outcome::translated;
    }
    switch (i.op) {
    case op_add: case op_adc: case op_sub: case op_sbb: case op_cmp: case op_and: case op_inc:
        return arithmetic(f, i);
    case op_stc:
        f.set_flag(flag::cf, ir.getTrue());
        return outcome::translated;
    case op_jmp:
        if (to.kind != relative)
            f.leave(f.read(to));
        else
            f.jump(f.next + u64(to.value));
        return outcome::translated;
    case op_call: {
        Value *there = to.kind == relative ? f.number(64, f.next + u64(to.value)) : f.read(to), *sp = f.moved_sp(f.sp(), -8);
        f.guest_store(sp, f.number(64, f.next));
        f.set_sp(sp);
        f.leave(there);
        return outcome::translated;
    }
    case op_ret: {
        Value *there = f.guest_load(f.sp(), 64);
        f.set_sp(f.moved_sp(f.sp(), 8 + (i.count ? to.value : 0)));
        f.leave(there);
        return outcome::translated;
    }
    case op_ud2:
        f.trap(6);
        return outcome::translated;
    case op_movdqa:
    case op_movdqu:
        if (i.op == op_movdqa && (to.kind == memory || from.kind == memory))
            f.trap_if(ir.CreateNot(f.test_aligned(f.address(to.kind == memory ? to : from), 16)), 13);
        if (to.kind == memory)
            f.guest_store(f.address(to), f.xmm(from.reg));
        else
            f.set_xmm(to.reg, xmm_or_memory(f, from));
        return outcome::translated;
    case op_paddd:
    case op_paddw: {
        if (to.kind != xmm_register)
            return outcome::not_translated;
        llvm::Type *lane = i.op == op_paddd ? ir.getInt32Ty() : ir.getInt16Ty();
        f.set_xmm(to.reg, ir.CreateAdd(f.as(f.xmm(to.reg), lane), f.as(xmm_or_memory(f, from), lane)));
        return outcome::translated;
    }
    case op_pshufd: {
        Value *v = f.as(xmm_or_memory(f, from), ir.getInt32Ty());
        int s = int(i.operands[2].value);
        f.set_xmm(to.reg, f.shuffle(v, v, {s & 3, s >> 2 & 3, s >> 4 & 3, s >> 6 & 3}));
        return outcome::translated;
    }
    case op_punpcklbw: {
        if (to.kind != xmm_register)
            return outcome::not_translated;
        int mask[16];
        for (int k = 0; k < 16; k++)
            mask[k] = k / 2 + (k & 1 ? 16 : 0);
        f.set_xmm(to.reg, f.shuffle(f.as(f.xmm(to.reg), ir.getInt8Ty()), f.as(xmm_or_memory(f, from), ir.getInt8Ty()), mask));
        return outcome::translated;
    }
    case op_fxch: {                                      // of registers that are not empty: no stack fault is made
        Value *status = f.field(offsetof(state, x87_status), ir.getInt64Ty()), *top = ir.CreateLShr(status, 11);
        Value *at[2][2], *had[2][2];
        for (int k = 0; k < 2; k++) {
            Value *r = ir.CreateAnd(k ? ir.CreateAdd(top, f.number(64, i.operands[i.count - 1].reg)) : top, f.number(64, 7));
            for (int h = 0; h < 2; h++) {
                at[k][h] = ir.CreateAdd(ir.CreateMul(r, f.number(64, sizeof(x87_value))), f.number(64, offsetof(state, x87) + 8 * h));
                had[k][h] = f.field(at[k][h], ir.getInt64Ty());
            }
        }
        for (int k = 0; k < 4; k++)
            f.set_field(at[k >> 1][k & 1], had[1 - (k >> 1)][k & 1]);
        f.set_field(offsetof(state, x87_status), ir.CreateAnd(status, f.number(64, ~u64{0x200})));       // C1
        return outcome::translated;
    }
    case op_movd:
        if (to.kind == xmm_register && from.kind != mmx_register) {
            Value *zero = llvm::Constant::getNullValue(llvm::FixedVectorType::get(ir.getInt32Ty(), 4));
            f.set_xmm(to.reg, f.insert(zero, f.read(from), 0));
            return outcome::translated;
        }
        if (from.kind == xmm_register && to.kind != mmx_register) {
            f.write(to, f.extract(f.as(f.xmm(from.reg), ir.getInt32Ty()), 0));
            return outcome::translated;
        }
        return outcome::not_translated;
    case op_pextrw:
        if (from.kind != xmm_register)
            return outcome::not_translated;
        {
            Value *v = f.extract(f.as(f.xmm(from.reg), ir.getInt16Ty()), u32(i.operands[2].value) & 7);
            f.write(to, to.kind == memory ? v : ir.CreateZExt(v, ir.getIntNTy(to.size)));
        }
        return outcome::translated;
    default:
        return outcome::not_translated;
    }
}
