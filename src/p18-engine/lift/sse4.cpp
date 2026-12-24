// The family `sse4` of instructions.tsv: SSE4.1 and SSE4.2. Page numbers are those of the PDF of Intel's combined manual, 325462;
// "ISA" is the Power ISA 2.07B.
//
// Lanes of the host's instructions called by name: see lift/sse_int.cpp. Rounding and the dot products are done inline when
// MXCSR lets them and, for the dot products, no lane is one where POWER8 differs from x86, else by a routine; where the flags
// of MXCSR lie: routines/sse_fp.h. The string compares find their 16 (or 8) result bits by a routine.
#include <string>

#include <llvm/IR/IntrinsicsPowerPC.h>
#include <llvm/IR/MDBuilder.h>

#include "lift.h"
#include "routines/sse_fp.h"

namespace p18 {
namespace {

using llvm::BasicBlock;
using llvm::Value;
namespace on = llvm::Intrinsic;

enum : u32 { rax = 0, rcx = 1, rdx = 2, general_protection_fault = 13, simd_floating_point = 19 };

struct sse4 {
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    const operand &to, &from;

    sse4(frame &f, const insn &i) : f(f), i(i), ir(f.ir), to(i.operands[0]), from(i.operands[1]) {}

    llvm::Type *type(u32 bits) const { return ir.getIntNTy(bits); }
    llvm::FixedVectorType *lanes_of(u32 bits) const { return llvm::FixedVectorType::get(type(bits), 128 / bits); }
    llvm::FixedVectorType *floats(u32 bits) const {
        return llvm::FixedVectorType::get(bits == 64 ? ir.getDoubleTy() : ir.getFloatTy(), 128 / bits);
    }
    Value *lanes(Value *v, u32 bits) const { return f.as(v, type(bits)); }
    Value *zero(u32 bits) const { return llvm::Constant::getNullValue(lanes_of(bits)); }
    static Value *all(Value *like, u64 v) { return llvm::ConstantInt::get(like->getType(), v); }
    u32 constant() const { return u32(i.operands[i.count - 1].value) & 0xFF; }
    Value *host(on::ID op, llvm::ArrayRef<Value *> v) const { return ir.CreateIntrinsic(op, v); }
    template <typename F> Value *constants(u32 bits, F lane) const {         // lane n is lane(n)
        Value *v = zero(bits);
        for (u32 n = 0; n < 128 / bits; n++)
            v = f.insert(v, f.number(bits, lane(n)), n);
        return v;
    }

    // "must be aligned on a 16-byte boundary", p. 260 and 276; #GP, p. 3395
    Value *source() const {
        if (from.kind != memory)
            return f.xmm(from.reg);
        Value *at = f.address(from);
        f.trap_if(ir.CreateNot(f.test_aligned(at, 16)), general_protection_fault);
        return f.guest_load(at, 128);
    }
    outcome set(Value *v) const {
        f.set_xmm(to.reg, v);
        return outcome::translated;
    }

    template <typename F> outcome made(u32 bits, F make) const {             // `make` gets the destination and the source
        Value *b = lanes(source(), bits);
        return set(make(lanes(f.xmm(to.reg), bits), b));
    }
    outcome each(u32 bits, on::ID op) const {
        return made(bits, [&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(op, a, b); });
    }
    outcome compared(llvm::CmpInst::Predicate p) const {
        return made(64, [&](Value *a, Value *b) { return ir.CreateSExt(ir.CreateICmp(p, a, b), a->getType()); });
    }
    outcome pack() const {                               // the two words of each half change places: see lift/sse_int.cpp
        return made(32, [&](Value *a, Value *b) {
            return f.shuffle(lanes(host(on::ppc_altivec_vpkswus, {a, b}), 32), zero(32), {1, 0, 3, 2});
        });
    }

    outcome chosen(u32 bits) const {                     // by the top bits of XMM0's lanes
        return made(bits, [&](Value *a, Value *b) {
            return ir.CreateSelect(ir.CreateICmpSLT(lanes(f.xmm(0), bits), zero(bits)), b, a);
        });
    }
    outcome blend(u32 bits) const {                      // by the bits of the constant
        return made(bits, [&](Value *a, Value *b) {
            llvm::SmallVector<int, 8> mask;
            for (u32 n = 0; n < 128 / bits; n++)
                mask.push_back(int(n + (constant() >> n & 1 ? 128 / bits : 0)));
            return f.shuffle(a, b, mask);
        });
    }

    // pmovsx, pmovzx: the low lanes of the source, from memory no more bytes than are used and at any address
    outcome extended(u32 narrow, u32 bits, bool sign) const {
        Value *v = from.kind == memory ? f.insert(zero(64), ir.CreateZExt(f.read(from), type(64)), 0) : f.xmm(from.reg);
        const u32 count = 128 / narrow, times = bits / narrow;
        llvm::SmallVector<int, 16> mask(count, sign ? -1 : int(count));
        for (u32 n = 0; n < 128 / bits; n++)
            mask[n * times + (sign ? times - 1 : 0)] = int(n);
        v = lanes(f.shuffle(lanes(v, narrow), zero(narrow), mask), bits);
        return set(sign ? ir.CreateAShr(v, all(v, bits - narrow)) : v);
    }

    // ptest: ZF when source and destination have no bit in common, CF when the source has none the destination lacks; the
    // others are 0, p. 1788
    outcome test() const {
        Value *b = lanes(source(), 64), *a = lanes(f.xmm(to.reg), 64);
        auto none = [&](Value *v) {
            return ir.CreateZExt(host(on::ppc_altivec_vcmpequd_p, {f.number(32, 2), v, zero(64)}), type(64));
        };
        Value *zf = none(ir.CreateAnd(b, a)), *cf = none(ir.CreateAnd(b, ir.CreateNot(a)));
        f.set_eflags(ir.CreateOr(ir.CreateShl(zf, u64{at_zf}), cf), six_flags);
        return outcome::translated;
    }

    // phminposuw: the least word and, above it, the number of the first lane that has it, p. 1587; found as the least of
    // word * 2^16 + number
    outcome least_word() const {
        Value *v = lanes(source(), 16), *numbers = constants(16, [](u32 n) { return n; });
        Value *x = lanes(f.shuffle(numbers, v, {0, 8, 1, 9, 2, 10, 3, 11}), 32);
        Value *y = lanes(f.shuffle(numbers, v, {4, 12, 5, 13, 6, 14, 7, 15}), 32);
        auto least = [&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(on::umin, a, b); };
        x = least(x, y);
        x = least(x, f.shuffle(x, x, {2, 3, 0, 1}));
        x = least(x, f.shuffle(x, x, {1, 0, 3, 2}));
        x = f.shuffle(lanes(x, 16), zero(16), {1, 0, 8, 8, 8, 8, 8, 8});
        return set(x);
    }

    // mpsadbw: four bytes of the source against those of the destination from each of eight bytes on, p. 1421. The word n of
    // the first part has the differences of bytes 0 and 1, of the second those of bytes 2 and 3.
    outcome differences() const {
        return made(8, [&](Value *a, Value *b) {
            const int left = int(constant() >> 2 & 1) * 4, right = int(constant() & 3) * 4;
            Value *sum = zero(16);
            for (int part = 0; part < 4; part += 2) {
                int x[16], y[16];
                for (int n = 0; n < 16; n++)
                    x[n] = left + part + n / 2 + n % 2, y[n] = right + part + n % 2;
                Value *p = f.shuffle(a, a, x), *q = f.shuffle(b, b, y);
                Value *d = lanes(ir.CreateSub(ir.CreateBinaryIntrinsic(on::umax, p, q), ir.CreateBinaryIntrinsic(on::umin, p, q)), 16);
                sum = ir.CreateAdd(sum, ir.CreateAdd(ir.CreateAnd(d, all(d, 0xFF)), ir.CreateLShr(d, all(d, 8))));
            }
            return sum;
        });
    }

    outcome extract(u32 bits) const {                    // to a register "zero-extended", p. 1572
        Value *v = f.extract(lanes(f.xmm(from.reg), bits), constant() & (128 / bits - 1));
        f.write(to, to.kind == memory ? v : ir.CreateZExt(v, type(to.size)));
        return outcome::translated;
    }
    outcome insert(u32 bits) const {
        Value *x = ir.CreateTrunc(f.read(from), type(bits));
        return set(f.insert(lanes(f.xmm(to.reg), bits), x, constant() & (128 / bits - 1)));
    }
    outcome insertps() const {                           // the lane of a source in memory is the only one, p. 1168
        const u32 n = constant();
        Value *x = from.kind == memory ? f.read(from) : f.extract(lanes(f.xmm(from.reg), 32), n >> 6);
        Value *v = f.insert(lanes(f.xmm(to.reg), 32), x, n >> 4 & 3);
        int mask[4];
        for (int k = 0; k < 4; k++)
            mask[k] = n >> k & 1 ? 4 : k;
        return set(f.shuffle(v, zero(32), mask));
    }

    // crc32: the remainder of the message times x^32 by the polynomial 11EDC6F41H, first bit lowest, p. 910. By two products
    // without carries (vpmsumd, ISA p. 338): the quotient, by floor(x^96 / polynomial) with its bits turned round, then the
    // quotient times the polynomial. Both work on the right halves of the registers, the left ones being multiplied by 0.
    outcome crc() const {
        const u32 bits = from.size;
        Value *data = ir.CreateZExt(f.read(from), type(64)), *before = ir.CreateZExt(f.gpr(to.reg, 32), type(64));
        Value *v = ir.CreateShl(ir.CreateXor(before, data), u64{64 - bits});
        auto right = [&](Value *x) { return f.insert(zero(64), x, 1); };
        Value *quotient = host(on::ppc_altivec_crypto_vpmsumd, {right(v), right(f.number(64, 0x4869EC38DEA713F1))});
        v = f.extract(host(on::ppc_altivec_crypto_vpmsumd, {quotient, right(f.number(64, 0x105EC76F1))}), 0);
        if (bits < 32)
            v = ir.CreateXor(v, ir.CreateLShr(before, u64{bits}));
        f.set_gpr(to.reg, v);                            // the upper half is 0
        return outcome::translated;
    }

    // The string compares, p. 1284 to 1287. Their memory operand may lie anywhere.
    outcome strings(bool lengths, bool to_mask) const {
        const u32 how = constant(), count = how & 1 ? 8 : 16;
        llvm::Type *whole = type(64);
        Value *b = from.kind == memory ? f.guest_load(f.address(from), 128) : f.xmm(from.reg), *a = f.xmm(to.reg);
        auto length = [&](Value *v, u32 reg) -> Value * {
            if (!lengths)
                return f.call("p18_sse_length", whole, {f.number(64, how & 1), v});
            const u32 bits = i.size == 64 ? 64 : 32;     // the magnitude, the least number's too, and at most all
            Value *n = ir.CreateBinaryIntrinsic(on::abs, f.gpr(reg, bits), ir.getFalse());
            return ir.CreateZExt(ir.CreateBinaryIntrinsic(on::umin, n, f.number(bits, count)), whole);
        };
        Value *in_a = length(a, rax), *in_b = length(b, rdx);
        Value *found = f.call("p18_sse_strings", whole, {f.number(64, how & 0x3F), a, b, in_a, in_b});
        if (!to_mask) {                                  // the first or the last, the number of lanes when there is none
            Value *n;
            if (how & 0x40)
                n = ir.CreateSelect(ir.CreateIsNull(found), f.number(64, count),
                                    ir.CreateSub(f.number(64, 63), ir.CreateBinaryIntrinsic(on::ctlz, found, ir.getFalse())));
            else
                n = ir.CreateBinaryIntrinsic(on::cttz, ir.CreateOr(found, u64{1} << count), ir.getTrue());
            f.set_gpr(rcx, n);
        } else if (how & 0x40) {                         // each bit as a lane
            const u32 bits = 128 / count;
            Value *v = lanes(f.insert(zero(64), found, 0), 8);
            v = lanes(count == 16 ? f.shuffle(v, v, {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1})
                                  : f.shuffle(v, v, std::vector<int>(16, 0)), bits);
            Value *bit = constants(bits, [](u32 n) { return u64{1} << n % 8; });
            f.set_xmm(0, ir.CreateSExt(ir.CreateICmpEQ(ir.CreateAnd(v, bit), bit), v->getType()));
        } else {
            f.set_xmm(0, f.insert(zero(64), found, 0));
        }
        auto put = [&](Value *when, u64 place) { return ir.CreateShl(ir.CreateZExt(when, whole), place); };
        Value *cf = put(ir.CreateIsNotNull(found), at_cf), *of = ir.CreateShl(ir.CreateAnd(found, 1), u64{at_of});
        Value *zf = put(ir.CreateICmpULT(in_b, f.number(64, count)), at_zf);
        Value *sf = put(ir.CreateICmpULT(in_a, f.number(64, count)), at_sf);
        f.set_eflags(ir.CreateOr(ir.CreateOr(cf, zf), ir.CreateOr(sf, of)), six_flags);
        return outcome::translated;
    }

    // Floating point. `make` gives the result inline when the bits `look` of MXCSR are `usual`, and a test for the lanes where
    // it is not x86's, or null; `routine` gives it always.
    struct result {
        Value *value, *wrong;
    };
    template <typename F, typename G> Value *either(u64 look, u64 usual, F make, G routine) const {
        BasicBlock *seldom = f.new_block(), *quick = f.new_block(), *end = f.new_block();
        llvm::MDNode *unlikely = llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights();
        Value *mode = ir.CreateAnd(f.field(offsetof(state, mxcsr), type(64)), f.number(64, look));
        ir.CreateCondBr(ir.CreateICmpNE(mode, f.number(64, usual)), seldom, quick, unlikely);

        ir.SetInsertPoint(quick);
        result m = make();
        quick = ir.GetInsertBlock();
        if (m.wrong)
            ir.CreateCondBr(m.wrong, seldom, end, unlikely);
        else
            ir.CreateBr(end);

        ir.SetInsertPoint(seldom);
        Value *other = routine(), *mxcsr = f.field(offsetof(state, mxcsr), type(64));
        f.set_field(offsetof(state, mxcsr), ir.CreateAnd(mxcsr, f.number(64, mxcsr_raise - 1)));
        f.trap_if(ir.CreateICmpUGE(mxcsr, f.number(64, mxcsr_raise)), simd_floating_point);
        seldom = ir.GetInsertBlock();
        ir.CreateBr(end);

        ir.SetInsertPoint(end);
        llvm::PHINode *v = ir.CreatePHI(m.value->getType(), 2);
        v->addIncoming(m.value, quick);
        v->addIncoming(other, seldom);
        return v;
    }
    // As inline assembly, because of the flags: see compared() in lift/sse_fp.cpp.
    Value *instruction(const std::string &name, Value *v) const {
        auto *t = llvm::FunctionType::get(v->getType(), {v->getType()}, false);
        llvm::CallInst *c = ir.CreateCall(t, llvm::InlineAsm::get(t, name + " ${0:x},${1:x}", "=^wa,^wa", true), {v});
        c->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());
        c->addFnAttr(llvm::Attribute::NoUnwind);
        c->addFnAttr(llvm::Attribute::WillReturn);
        return c;
    }

    // To nearest, halves to even, whatever FPSCR says, and with no flag but that of a signaling NaN: POWER8 has it for
    // singles, but without that flag. Of doubles it rounds halves away from zero (ISA p. 591); of a half, the number
    // toward zero is taken instead when it is even. From 2^52 on there are no halves.
    Value *nearest(Value *v, u32 bits) const {
        if (bits == 32) {
            instruction("xvrspi", v);
            return lanes(host(on::ppc_altivec_vrfin, {ir.CreateBitCast(v, floats(32))}), 32);
        }
        auto number = [&](Value *x) { return ir.CreateBitCast(x, floats(64)); };
        auto cut = [&](Value *x) { return ir.CreateUnaryIntrinsic(on::trunc, x); };
        auto same = [&](Value *x, Value *y) { return ir.CreateICmpEQ(lanes(x, 64), lanes(y, 64)); };
        Value *half = llvm::ConstantFP::get(floats(64), 0.5);
        Value *away = instruction("xvrdpi", v), *size = ir.CreateAnd(v, all(v, ~u64{0} >> 1));
        Value *small = number(ir.CreateSelect(ir.CreateICmpULT(size, all(v, 0x4330000000000000)), v, zero(64)));
        Value *toward = cut(small), *rest = ir.CreateAnd(lanes(ir.CreateFSub(small, toward), 64), all(v, ~u64{0} >> 1));
        Value *halved = ir.CreateFMul(toward, half);
        Value *lower = ir.CreateAnd(same(rest, half), same(cut(halved), halved));
        return ir.CreateSelect(lower, lanes(toward, 64), away);
    }

    // round, p. 1872 to 1880: bits 0 and 1 the rule, bit 2 that of MXCSR instead, bit 3 no PE. The flags: PE for a number that
    // is none, IE for a signaling NaN; a denormal operand has none.
    outcome rounded(u32 bits, bool scalar) const {
        const u32 how = constant() & 15;
        const bool current = how & 4, silent = how & 8;
        Value *v;
        if (scalar) {                                    // in all lanes alike
            v = from.kind == memory ? f.guest_load(f.address(from), bits) : f.extract(lanes(f.xmm(from.reg), bits), 0);
            v = ir.CreateVectorSplat(128 / bits, v);
        } else {
            v = lanes(source(), bits);
        }
        const u64 masks = (mxcsr_ie | (silent ? 0 : mxcsr_pe)) << 7;
        const u64 look = masks | mxcsr_daz | (current && silent ? 0x6000 : 0);
        Value *r = either(look, masks, [&] {
            const std::string name = bits == 64 ? "xvrdpi" : "xvrspi";
            if (current && !silent)
                return result{instruction(name + "c", v), nullptr};
            if (!silent)
                instruction(name + "c", v);              // for its flags, which are the same by any rule
            Value *w = current || !(how & 3) ? nearest(v, bits) : instruction(name + "?mpz"[how & 3], v);
            return result{w, nullptr};
        }, [&] {
            return lanes(f.call_with_state("p18_sse_round", f.xmm(0)->getType(),
                                           {f.number(64, how | (bits == 64 ? sse_double : 0)), f.as_xmm(v)}, false), bits);
        });
        return set(scalar ? f.insert(lanes(f.xmm(to.reg), bits), f.extract(r, 0), 0) : r);
    }

    // dpps, dppd, p. 981 to 985: the products of the lanes that bits 4 to 7 name, else +0, their sum, two and two first; to the
    // lanes that bits 0 to 3 name, else +0.
    outcome dot(u32 bits) const {
        const u32 how = constant(), count = 128 / bits;
        auto kept = [&](Value *v, u32 which) {
            return ir.CreateAnd(v, constants(bits, [&](u32 n) { return which >> n & 1 ? ~u64{0} : 0; }));
        };
        Value *b = kept(lanes(source(), bits), how >> 4), *a = kept(lanes(f.xmm(to.reg), bits), how >> 4);
        const u64 least_normal = bits == 64 ? 0x0010000000000000 : 0x00800000;
        Value *r = either(mxcsr_mode, mxcsr_ordinary, [&] {
            f.function->addFnAttr(llvm::Attribute::StrictFP);
            auto strict = [&](on::ID op, Value *x, Value *y) {
                x = ir.CreateBitCast(x, floats(bits)), y = ir.CreateBitCast(y, floats(bits));
                return lanes(ir.CreateConstrainedFPIntrinsic(op, {floats(bits)}, {x, y}, {}, "", nullptr,
                                                             llvm::RoundingMode::Dynamic, llvm::fp::ebStrict), bits);
            };
            // Every test is brought to "below twice the least normal number, less 1", as in lift/sse_fp.cpp: a denormal number,
            // a product that may be tiny, a NaN.
            auto twice = [&](Value *x) { return ir.CreateShl(x, 1); };
            auto least = [&](Value *x, Value *y) { return ir.CreateBinaryIntrinsic(on::umin, x, y); };
            auto denormal = [&](Value *x) { return ir.CreateAdd(twice(x), all(x, ~u64{0})); };
            Value *p = strict(on::experimental_constrained_fmul, a, b);
            Value *none = ir.CreateSExt(ir.CreateICmpEQ(least(twice(a), twice(b)), zero(bits)), p->getType());
            Value *w = least(least(denormal(a), denormal(b)), ir.CreateOr(ir.CreateAnd(p, all(p, ~(u64{1} << (bits - 1)))), none));
            Value *s = p;
            if (count == 4) {
                s = strict(on::experimental_constrained_fadd, p, f.shuffle(p, p, {1, 0, 3, 2}));
                w = least(w, denormal(s));
                s = strict(on::experimental_constrained_fadd, s, f.shuffle(s, s, {2, 3, 0, 1}));
            } else {
                s = strict(on::experimental_constrained_fadd, p, f.shuffle(p, p, {1, 0}));
            }
            w = least(w, ir.CreateNot(twice(s)));
            Value *below = host(bits == 64 ? on::ppc_altivec_vcmpgtud_p : on::ppc_altivec_vcmpgtuw_p,
                                {f.number(32, 1), all(p, 2 * least_normal - 1), w});
            return result{s, ir.CreateIsNotNull(below)};
        }, [&] {
            return lanes(f.call_with_state("p18_sse_dot", f.xmm(0)->getType(),
                                           {f.number(64, bits == 64 ? sse_double : 0), f.as_xmm(a), f.as_xmm(b)}, false), bits);
        });
        return set(kept(r, how));
    }
};

}  // namespace

outcome lift_sse4(frame &f, const insn &i) {
    if (i.count < 2)
        return outcome::not_translated;
    const sse4 s(f, i);
    switch (i.op) {
    case op_pblendvb: return s.chosen(8);
    case op_blendvps: return s.chosen(32);
    case op_blendvpd: return s.chosen(64);
    case op_pblendw: return s.blend(16);
    case op_blendps: return s.blend(32);
    case op_blendpd: return s.blend(64);
    case op_ptest: return s.test();
    case op_pmovsxbw: return s.extended(8, 16, true);
    case op_pmovsxbd: return s.extended(8, 32, true);
    case op_pmovsxbq: return s.extended(8, 64, true);
    case op_pmovsxwd: return s.extended(16, 32, true);
    case op_pmovsxwq: return s.extended(16, 64, true);
    case op_pmovsxdq: return s.extended(32, 64, true);
    case op_pmovzxbw: return s.extended(8, 16, false);
    case op_pmovzxbd: return s.extended(8, 32, false);
    case op_pmovzxbq: return s.extended(8, 64, false);
    case op_pmovzxwd: return s.extended(16, 32, false);
    case op_pmovzxwq: return s.extended(16, 64, false);
    case op_pmovzxdq: return s.extended(32, 64, false);
    case op_pminsb: return s.each(8, on::smin);
    case op_pminsd: return s.each(32, on::smin);
    case op_pminuw: return s.each(16, on::umin);
    case op_pminud: return s.each(32, on::umin);
    case op_pmaxsb: return s.each(8, on::smax);
    case op_pmaxsd: return s.each(32, on::smax);
    case op_pmaxuw: return s.each(16, on::umax);
    case op_pmaxud: return s.each(32, on::umax);
    case op_pmulld: return s.made(32, [&](Value *a, Value *b) { return f.ir.CreateMul(a, b); });
    case op_pmuldq: return s.made(32, [&](Value *a, Value *b) { return s.host(on::ppc_altivec_vmulosw, {a, b}); });
    case op_packusdw: return s.pack();
    case op_pcmpeqq: return s.compared(llvm::CmpInst::ICMP_EQ);
    case op_pcmpgtq: return s.compared(llvm::CmpInst::ICMP_SGT);
    case op_phminposuw: return s.least_word();
    case op_mpsadbw: return s.differences();
    case op_movntdqa: return s.set(s.source());
    case op_dpps: return s.dot(32);
    case op_dppd: return s.dot(64);
    case op_roundps: return s.rounded(32, false);
    case op_roundpd: return s.rounded(64, false);
    case op_roundss: return s.rounded(32, true);
    case op_roundsd: return s.rounded(64, true);
    case op_insertps: return s.insertps();
    case op_pinsrb: return s.insert(8);
    case op_pinsrd: return s.insert(32);
    case op_pinsrq: return s.insert(64);
    case op_pextrb: return s.extract(8);
    case op_pextrw: return s.extract(16);
    case op_pextrd:
    case op_extractps: return s.extract(32);
    case op_pextrq: return s.extract(64);
    case op_pcmpestrm: return s.strings(true, true);
    case op_pcmpestri: return s.strings(true, false);
    case op_pcmpistrm: return s.strings(false, true);
    case op_pcmpistri: return s.strings(false, false);
    case op_crc32: return s.crc();
    default: return outcome::not_translated;
    }
}

}  // namespace p18
