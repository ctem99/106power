// The family `sse3` of instructions.tsv: SSE3, and SSSE3 on XMM registers.
// Page numbers are those of the PDF of Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B.
//
// The additions in floating point are those of the family sse_fp (lift/sse_fp.cpp says how and why): one POWER8 operation for
// all lanes in MXCSR's ordinary mode, its routine p18_sse_exact for any other mode and for lanes where POWER8 is not as x86.
// Here only the lanes are set side by side before.
#include <llvm/IR/IntrinsicsPowerPC.h>
#include <llvm/IR/MDBuilder.h>

#include "lift.h"
#include "routines/sse_fp.h"

namespace p18 {
namespace {

using llvm::BasicBlock;
using llvm::Value;
namespace on = llvm::Intrinsic;

enum : u32 { general_protection_fault = 13, simd_floating_point = 19 };

struct sse3 {
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    const operand &to, &from;

    sse3(frame &f, const insn &i) : f(f), i(i), ir(f.ir), to(i.operands[0]), from(i.operands[1]) {}

    Value *lanes(Value *v, u32 bits) const { return f.as(v, ir.getIntNTy(bits)); }
    static Value *all(Value *like, u64 v) { return llvm::ConstantInt::get(like->getType(), v); }

    // "must be aligned on a 16-byte boundary", p. 260 and 276; #GP, p. 3395
    Value *source() const {
        if (from.kind != memory)
            return f.xmm(from.reg);
        Value *at = f.address(from);
        f.trap_if(ir.CreateNot(f.test_aligned(at, 16)), general_protection_fault);
        return f.guest_load(at, 128);
    }
    outcome set(Value *v) const {
        f.set_xmm(to.reg, f.as_xmm(v));
        return outcome::translated;
    }

    template <typename F> outcome made(u32 bits, F make) const {      // `make` gets the destination and the source
        Value *b = lanes(source(), bits);
        return set(make(lanes(f.xmm(to.reg), bits), b));
    }
    outcome rearranged(u32 bits, llvm::ArrayRef<int> mask) const {    // lanes of the source alone
        Value *b = lanes(source(), bits);
        return set(f.shuffle(b, b, mask));
    }
    // Every second lane of the destination, then of the source: the left or the right operands of a horizontal operation.
    Value *every_second(Value *a, Value *b, int first) const {
        llvm::SmallVector<int, 8> mask;
        for (int n = int(a->getType()->getPrimitiveSizeInBits() / a->getType()->getScalarSizeInBits()), k = 0; k < n; k++)
            mask.push_back(2 * k + first);
        return f.shuffle(a, b, mask);
    }
    template <typename F> outcome paired(u32 bits, F make) const {
        return made(bits, [&](Value *a, Value *b) { return make(every_second(a, b, 0), every_second(a, b, 1)); });
    }
    outcome horizontal(u32 bits, llvm::Instruction::BinaryOps op) const {
        return paired(bits, [&](Value *a, Value *b) { return ir.CreateBinOp(op, a, b); });
    }
    outcome horizontal(u32 bits, on::ID op) const {
        return paired(bits, [&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(op, a, b); });
    }

    // pshufb: bits 0 to 3 of a byte of the mask name a byte of the destination, bit 7 clears, p. 1711. vperm counts the bytes
    // from the left, where byte b of x86 is byte b ^ 7 on hosts of either byte order; it looks at 5 bits, and both its
    // registers are the destination.
    outcome chosen_bytes() const {
        return made(8, [&](Value *a, Value *b) {
            Value *words = lanes(a, 32);
            Value *v = ir.CreateIntrinsic(on::ppc_altivec_vperm, {words, words, ir.CreateXor(b, all(b, 7))});
            return ir.CreateAnd(lanes(v, 8), ir.CreateNot(ir.CreateAShr(b, all(b, 7))));
        });
    }
    // palignr: the destination above the source, shifted right by bytes; zeros come in from above, p. 1505
    outcome joined() const {
        const int n = int(std::min(u32(i.operands[2].value) & 0xFF, 32u));
        return made(8, [&](Value *a, Value *b) {
            Value *zero = all(a, 0);
            // From 16 on the source is not needed, only its faults. Its value is kept all the same, at the cost of a vperm, for
            // the check of byte order in tools/p18-engine/family.py, which looks for that vperm in each load of 16 bytes.
            if (n >= 16 && from.kind == memory) {
                auto *type = llvm::FunctionType::get(ir.getVoidTy(), {b->getType()}, false);
                ir.CreateCall(type, llvm::InlineAsm::get(type, "", "^wa", true), {b});
            }
            int mask[16];
            for (int k = 0; k < 16; k++)
                mask[k] = n < 16 ? k + n : std::min(k + n - 16, 16);
            return n < 16 ? f.shuffle(b, a, mask) : f.shuffle(a, zero, mask);
        });
    }
    outcome magnitude(u32 bits) const {                  // of the least number the same bits
        return set(ir.CreateBinaryIntrinsic(on::abs, lanes(source(), bits), ir.getFalse()));
    }
    outcome signs(u32 bits) const {                      // psign: the destination negated, cleared or kept, p. 1726
        return made(bits, [&](Value *a, Value *b) {
            Value *less = ir.CreateAShr(b, all(b, bits - 1));
            Value *v = ir.CreateSub(ir.CreateXor(a, less), less);
            return ir.CreateAnd(v, ir.CreateNot(ir.CreateSExt(ir.CreateICmpEQ(b, all(b, 0)), v->getType())));
        });
    }
    // pmaddubsw: unsigned bytes of the destination by signed ones of the source; a product fits in 16 bits, p. 1600
    outcome byte_products() const {
        return made(16, [&](Value *a, Value *b) {
            Value *eight = all(a, 8);
            Value *low = ir.CreateMul(ir.CreateAnd(a, all(a, 0xFF)), ir.CreateAShr(ir.CreateShl(b, eight), eight));
            Value *high = ir.CreateMul(ir.CreateLShr(a, eight), ir.CreateAShr(b, eight));
            return ir.CreateBinaryIntrinsic(on::sadd_sat, low, high);
        });
    }
    // pmulhrsw: (a * b + 4000h) >> 15 cut to 16 bits, p. 1664. vmhraddshs adds a third number and saturates, which only
    // (-32768)^2 would reach; with -1 as that number nothing does.
    outcome rounded_products() const {
        return made(16, [&](Value *a, Value *b) {
            Value *v = ir.CreateIntrinsic(on::ppc_altivec_vmhraddshs, {a, b, all(a, 0xFFFF)});
            return ir.CreateAdd(v, all(a, 1));
        });
    }

    // Floating point: a + b or a - b in all lanes; `flip`, for addsub: the sign bits that make some of the sums differences.
    // Flipped, a NaN would give a result of the wrong sign: the inline code leaves every NaN to the routine then, which gets
    // the NaNs as they were.
    outcome arithmetic(u32 bits, sse_operation which, Value *a, Value *b, Value *flip) const {
        auto *numbers = llvm::cast<llvm::FixedVectorType>(a->getType());
        auto *floats = llvm::FixedVectorType::get(bits == 64 ? ir.getDoubleTy() : ir.getFloatTy(), numbers->getNumElements());
        const u64 least_normal = bits == 64 ? 0x0010000000000000 : 0x00800000;
        const u64 infinity = bits == 64 ? 0x7FF0000000000000 : 0x7F800000;
        auto twice = [&](Value *v) { return ir.CreateShl(v, 1); };
        auto least = [&](Value *x, Value *y) { return ir.CreateBinaryIntrinsic(on::umin, x, y); };

        BasicBlock *seldom = f.new_block(), *quick = f.new_block(), *end = f.new_block();
        llvm::MDNode *unlikely = llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights();
        Value *mode = ir.CreateAnd(f.field(offsetof(state, mxcsr), ir.getInt64Ty()), f.number(64, mxcsr_mode));
        ir.CreateCondBr(ir.CreateICmpNE(mode, f.number(64, mxcsr_ordinary)), seldom, quick, unlikely);

        // The tests, all of the form "below bound": twice the magnitude less 1 of a denormal operand; the bits in which the
        // result is not POWER's new NaN, or for addsub those in which twice its magnitude is not all ones.
        ir.SetInsertPoint(quick);
        f.function->addFnAttr(llvm::Attribute::StrictFP);
        Value *second = flip ? ir.CreateXor(b, flip) : b;
        Value *result = ir.CreateBitCast(ir.CreateConstrainedFPIntrinsic(
            which == sse_add ? on::experimental_constrained_fadd : on::experimental_constrained_fsub, {floats},
            {ir.CreateBitCast(a, floats), ir.CreateBitCast(second, floats)}, {}, "", nullptr, llvm::RoundingMode::Dynamic,
            llvm::fp::ebStrict), numbers);
        Value *wrong = least(ir.CreateAdd(twice(a), all(a, ~u64{0})), ir.CreateAdd(twice(b), all(b, ~u64{0})));
        wrong = least(wrong, flip ? ir.CreateNot(twice(result)) : ir.CreateXor(result, all(a, infinity | least_normal >> 1)));
        Value *found = ir.CreateIntrinsic(bits == 64 ? on::ppc_altivec_vcmpgtud_p : on::ppc_altivec_vcmpgtuw_p,
                                          {f.number(32, 1), all(a, 2 * least_normal - 1), wrong});    // 1: "not in no lane"
        ir.CreateCondBr(ir.CreateIsNotNull(found), seldom, end, unlikely);

        ir.SetInsertPoint(seldom);
        if (flip)
            b = ir.CreateSelect(ir.CreateICmpUGT(twice(b), all(b, 2 * infinity)), b, ir.CreateXor(b, flip));
        Value *exact = f.call_with_state("p18_sse_exact", f.xmm(0)->getType(),
                                         {f.number(64, which | (bits == 64 ? sse_double : 0)), f.as_xmm(a), f.as_xmm(b)}, false);
        exact = ir.CreateBitCast(exact, numbers);
        Value *mxcsr = f.field(offsetof(state, mxcsr), ir.getInt64Ty());
        f.set_field(offsetof(state, mxcsr), ir.CreateAnd(mxcsr, f.number(64, mxcsr_raise - 1)));
        f.trap_if(ir.CreateICmpUGE(mxcsr, f.number(64, mxcsr_raise)), simd_floating_point);
        seldom = ir.GetInsertBlock();
        ir.CreateBr(end);

        ir.SetInsertPoint(end);
        llvm::PHINode *v = ir.CreatePHI(numbers, 2);
        v->addIncoming(result, quick);
        v->addIncoming(exact, seldom);
        return set(v);
    }
    // haddps and its like: the lower lane is the first operand, p. 1147, 1151. Of haddps p. 1140 names the lower lane first and
    // p. 1142 the upper, which matters only for two NaNs.
    outcome horizontal(u32 bits, sse_operation which) const {
        Value *b = lanes(source(), bits), *a = lanes(f.xmm(to.reg), bits);
        return arithmetic(bits, which, every_second(a, b, 0), every_second(a, b, 1), nullptr);
    }
    outcome alternating(u32 bits) const {                // addsub: even lanes are differences, p. 730, 732
        Value *b = lanes(source(), bits), *a = lanes(f.xmm(to.reg), bits), *flip = all(a, 0);
        for (u32 n = 0; n < 128 / bits; n += 2)
            flip = f.insert(flip, f.number(bits, u64{1} << (bits - 1)), n);
        return arithmetic(bits, sse_add, a, b, flip);
    }
};

}  // namespace

outcome lift_sse3(frame &f, const insn &i) {
    using I = llvm::Instruction;
    const sse3 s(f, i);
    switch (i.op) {
    case op_addsubps: return s.alternating(32);
    case op_addsubpd: return s.alternating(64);
    case op_haddps: return s.horizontal(32, sse_add);
    case op_haddpd: return s.horizontal(64, sse_add);
    case op_hsubps: return s.horizontal(32, sse_sub);
    case op_hsubpd: return s.horizontal(64, sse_sub);

    case op_lddqu: return s.set(f.read(s.from));         // of any alignment, like the 64 bits of movddup
    case op_movddup:
        if (s.from.kind == memory)
            return s.set(f.ir.CreateVectorSplat(2, f.read(s.from)));
        return s.rearranged(64, {0, 0});
    case op_movsldup: return s.rearranged(32, {0, 0, 2, 2});
    case op_movshdup: return s.rearranged(32, {1, 1, 3, 3});

    case op_pshufb: return s.chosen_bytes();
    case op_palignr: return s.joined();
    case op_pabsb: return s.magnitude(8);
    case op_pabsw: return s.magnitude(16);
    case op_pabsd: return s.magnitude(32);
    case op_psignb: return s.signs(8);
    case op_psignw: return s.signs(16);
    case op_psignd: return s.signs(32);
    case op_phaddw: return s.horizontal(16, I::Add);
    case op_phaddd: return s.horizontal(32, I::Add);
    case op_phaddsw: return s.horizontal(16, on::sadd_sat);
    case op_phsubw: return s.horizontal(16, I::Sub);
    case op_phsubd: return s.horizontal(32, I::Sub);
    case op_phsubsw: return s.horizontal(16, on::ssub_sat);
    case op_pmaddubsw: return s.byte_products();
    case op_pmulhrsw: return s.rounded_products();
    default: return outcome::not_translated;
    }
}

}  // namespace p18
