// The family `sse_cvt` of instructions.tsv: conversions of SSE and SSE2 between integers, singles and doubles, in XMM and general
// registers. Page numbers are those of the PDF of Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B.
//
// Each is done by the POWER8 instruction for vectors that converts so, when MXCSR has nothing for it that POWER8 lacks and no
// lane is one where the two differ (a number that does not fit, a denormal one, a tiny result), else by a routine. Both tests
// come before the conversion, since it leaves its flags in FPSCR (routines/sse_fp.h). A scalar is converted in all lanes alike.
//
// POWER8 has the narrow side of a conversion between 32 and 64 bits in the upper half of each doubleword (ISA PDF p. 525, 534),
// which are the 32-bit lanes 1 and 3; the routine does the same.
#include <string>

#include <llvm/IR/IntrinsicsPowerPC.h>
#include <llvm/IR/MDBuilder.h>

#include "lift.h"
#include "routines/sse_cvt.h"

namespace p18 {
namespace {

using llvm::BasicBlock;
using llvm::Value;
namespace on = llvm::Intrinsic;

enum : u32 { general_protection_fault = 13, simd_floating_point = 19 };

enum format { i32, i64, f32, f64 };
u32 width(format k) { return k == i32 || k == f32 ? 32 : 64; }
bool integer(format k) { return k == i32 || k == i64; }

struct sse_cvt {
    frame &f;
    llvm::IRBuilder<> &ir;
    const operand &to, &from;
    const format have, want;
    const bool scalar, truncate;

    llvm::Type *word() const { return ir.getInt32Ty(); }
    Value *everywhere(Value *v) const {
        return f.as_xmm(ir.CreateVectorSplat(128 / v->getType()->getIntegerBitWidth(), v));
    }

    // The lanes to convert, as an XMM register.
    Value *source() const {
        if (scalar && integer(have))                     // 32 bits were made 64: the result is the same
            return everywhere(ir.CreateSExt(f.read(from), ir.getInt64Ty()));
        if (scalar)
            return everywhere(from.kind == memory ? f.guest_load(f.address(from), width(have))
                                                  : f.extract(f.as(f.xmm(from.reg), ir.getIntNTy(width(have))), 0));
        const bool half = width(have) < width(want);     // two lanes of 32 bits: 64 bits of memory, of any alignment
        Value *v;
        if (from.kind != memory) {
            v = f.xmm(from.reg);
        } else if (half) {
            v = everywhere(f.guest_load(f.address(from), 64));
        } else {                                         // "must be aligned on a 16-byte boundary", p. 260; #GP, p. 3395
            Value *at = f.address(from);
            f.trap_if(ir.CreateNot(f.test_aligned(at, 16)), general_protection_fault);
            v = f.guest_load(at, 128);
        }
        if (half)
            v = f.as(v, word()), v = f.shuffle(v, v, {0, 0, 1, 1});
        return f.as_xmm(v);
    }

    outcome set(Value *v) const {
        const bool narrowed = width(have) > width(want);
        llvm::Type *lane = ir.getIntNTy(width(want));
        if (to.kind != xmm_register) {
            if (narrowed)                                // the upper half of the doubleword is nearer than lane 1
                f.write(to, ir.CreateTrunc(ir.CreateLShr(f.extract(v, 0), 32), lane));
            else
                f.write(to, f.extract(f.as(v, lane), 0));
            return outcome::translated;
        }
        if (scalar)                                      // the rest of the destination stays
            v = f.insert(f.as(f.xmm(to.reg), lane), f.extract(f.as(v, lane), narrowed ? 1 : 0), 0);
        else if (narrowed)                               // the upper half is 0
            v = f.as(v, lane), v = f.shuffle(v, llvm::Constant::getNullValue(v->getType()), {1, 3, 4, 5});
        f.set_xmm(to.reg, f.as_xmm(v));
        return outcome::translated;
    }

    // As inline assembly, because of the flags: see compared() in lift/sse_fp.cpp.
    Value *instruction(const std::string &name, Value *v) const {
        auto *type = llvm::FunctionType::get(v->getType(), {v->getType()}, false);
        llvm::CallInst *c = ir.CreateCall(type, llvm::InlineAsm::get(type, name + " ${0:x},${1:x}", "=^wa,^wa", true), {v});
        c->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());
        c->addFnAttr(llvm::Attribute::NoUnwind);
        c->addFnAttr(llvm::Attribute::WillReturn);
        return c;
    }
    Value *converted(Value *v) const {
        static const char *const whole[] = {"sxw", "sxd", "sp", "dp"}, *const result[] = {"sxws", "sxds", "sp", "dp"};
        if (integer(want) && !truncate)
            v = instruction(have == f32 ? "xvrspic" : "xvrdpic", v);
        return instruction(std::string("xvcv") + whole[have] + result[want], v);
    }

    // What the inline way needs of MXCSR: the exceptions it may find are masked, and no DAZ where a denormal number would come
    // through. The others are found by unfit().
    u64 looked_at() const {
        if (integer(have))
            return mxcsr_pe << 7;
        if (integer(want))
            return mxcsr_pe << 7 | mxcsr_daz;
        return want == f64 ? mxcsr_ie << 7 : (mxcsr_ie | mxcsr_oe | mxcsr_pe) << 7;
    }
    // Some lane is not for the inline way. Twice a number is its magnitude, without the sign.
    Value *unfit(Value *v) const {
        const u32 bits = width(have);
        v = f.as(v, ir.getIntNTy(bits));
        auto all = [&](u64 n) { return llvm::ConstantInt::get(v->getType(), n); };
        Value *more, *less;
        Value *twice = ir.CreateShl(v, 1);
        if (integer(want)) {                             // above the largest that fits however it is rounded
            const u64 most = have == f32 ? (want == i32 ? 0x4EFFFFFF : 0x5EFFFFFF)
                                         : (want == i32 ? 0x41DFFFFFFFC00000 : 0x43DFFFFFFFFFFFFF);
            more = twice, less = all(2 * most);
        } else {                                         // below the least normal number, but not 0
            const u64 least = have == f32 ? 0x00800000 : 0x3810000000000000;
            more = all(2 * least - 1), less = ir.CreateAdd(twice, all(~u64{0}));
        }
        return ir.CreateIsNotNull(ir.CreateIntrinsic(bits == 64 ? on::ppc_altivec_vcmpgtud_p : on::ppc_altivec_vcmpgtuw_p,
                                                     {f.number(32, 1), more, less}));
    }

    outcome convert() const {
        Value *v = source();
        if (integer(have) && want == f64 && (have == i32 || from.size == 32))       // always exact
            return set(converted(v));
        BasicBlock *next = f.new_block(), *seldom = f.new_block(), *end = f.new_block();
        llvm::MDNode *unlikely = llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights();
        const u64 look = looked_at();
        Value *mode = ir.CreateAnd(f.field(offsetof(state, mxcsr), ir.getInt64Ty()), f.number(64, look));
        ir.CreateCondBr(ir.CreateICmpNE(mode, f.number(64, look & mxcsr_masks)), seldom, next, unlikely);

        ir.SetInsertPoint(next);
        if (!integer(have)) {
            BasicBlock *quick = f.new_block();
            ir.CreateCondBr(unfit(v), seldom, quick, unlikely);
            ir.SetInsertPoint(quick);
        }
        Value *usual = converted(v);
        BasicBlock *quick = ir.GetInsertBlock();
        ir.CreateBr(end);

        ir.SetInsertPoint(seldom);
        const u64 what = (width(have) == 64 ? cvt_from_double : 0) | (integer(have) ? cvt_from_integer : 0) |
                         (width(want) == 64 ? cvt_to_double : 0) | (integer(want) ? cvt_to_integer : 0) |
                         (truncate ? cvt_truncate : 0) | (scalar ? cvt_scalar : 0);
        Value *other = f.call_with_state("p18_sse_convert", v->getType(), {f.number(64, what), v}, false);
        Value *mxcsr = f.field(offsetof(state, mxcsr), ir.getInt64Ty());
        f.set_field(offsetof(state, mxcsr), ir.CreateAnd(mxcsr, f.number(64, mxcsr_raise - 1)));
        f.trap_if(ir.CreateICmpUGE(mxcsr, f.number(64, mxcsr_raise)), simd_floating_point);
        seldom = ir.GetInsertBlock();
        ir.CreateBr(end);

        ir.SetInsertPoint(end);
        llvm::PHINode *result = ir.CreatePHI(v->getType(), 2);
        result->addIncoming(usual, quick);
        result->addIncoming(other, seldom);
        return set(result);
    }
};

}  // namespace

outcome lift_sse_cvt(frame &f, const insn &i) {
    if (i.count < 2)
        return outcome::not_translated;
    const operand &to = i.operands[0], &from = i.operands[1];
    auto packed = [&](format have, format want, bool truncate = false) {
        return sse_cvt{f, f.ir, to, from, have, want, false, truncate}.convert();
    };
    auto scalar = [&](format have, format want, bool truncate = false) {
        return sse_cvt{f, f.ir, to, from, have, want, true, truncate}.convert();
    };
    const format number = to.size == 64 ? i64 : i32;       // cvtsd2si and its like: the general register's
    switch (i.op) {
    case op_cvtps2pd: return packed(f32, f64);
    case op_cvtpd2ps: return packed(f64, f32);
    case op_cvtss2sd: return scalar(f32, f64);
    case op_cvtsd2ss: return scalar(f64, f32);
    case op_cvtdq2ps: return packed(i32, f32);
    case op_cvtdq2pd: return packed(i32, f64);
    case op_cvtps2dq: return packed(f32, i32);
    case op_cvttps2dq: return packed(f32, i32, true);
    case op_cvtpd2dq: return packed(f64, i32);
    case op_cvttpd2dq: return packed(f64, i32, true);
    case op_cvtss2si: return scalar(f32, number);
    case op_cvttss2si: return scalar(f32, number, true);
    case op_cvtsd2si: return scalar(f64, number);
    case op_cvttsd2si: return scalar(f64, number, true);
    case op_cvtsi2ss: return scalar(i64, f32);
    case op_cvtsi2sd: return scalar(i64, f64);
    default: return outcome::not_translated;
    }
}

}  // namespace p18
