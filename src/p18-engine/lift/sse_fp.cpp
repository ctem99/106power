// The family `sse_fp` of instructions.tsv: arithmetic, comparisons and estimates of SSE and SSE2 in floating point, and MXCSR.
// Page numbers are those of the PDF of Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B.
//
// Each is done by the POWER8 instruction of the same name when MXCSR is in its ordinary mode and no lane is one where the two
// differ, else by a routine (routines/sse_fp.h says which mode that is, and where the flags lie). There are two translations of
// each (chain.h): the quick one, for the ordinary mode, does the operation and tells the chain what has to be tested; the
// careful one tests the mode and the lanes by itself and calls the routine. The estimates have the careful one alone. A scalar
// operation on floats, and the careful one on doubles, is done in all lanes alike: so the other lanes raise no flags of their own.
#include <string>

#include <llvm/IR/IntrinsicsPowerPC.h>
#include <llvm/IR/MDBuilder.h>

#include "chain.h"
#include "routines/sse_fp.h"

namespace p18 {
namespace {

using llvm::BasicBlock;
using llvm::Value;
namespace on = llvm::Intrinsic;

enum : u32 { general_protection_fault = 13, simd_floating_point = 19 };

struct sse_fp {
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    const operand &to, &from;
    const bool scalar;
    const u32 bits, count;
    const u64 variant;                                   // what the routines have to know beside the operation
    chain *const all_of_it;                              // null when it is lifted by itself
    const bool quick;
    llvm::FixedVectorType *numbers, *floats;             // the lanes as integers and as floating point

    sse_fp(frame &f, const insn &i, u32 bits, bool scalar)
        : f(f), i(i), ir(f.ir), to(i.operands[0]), from(i.operands[1]), scalar(scalar), bits(bits), count(128 / bits),
          variant((bits == 64 ? sse_double : 0) | (scalar ? sse_scalar : 0)), all_of_it(f.current), quick(all_of_it && all_of_it->quick),
          numbers(llvm::FixedVectorType::get(ir.getIntNTy(bits), count)),
          floats(llvm::FixedVectorType::get(bits == 64 ? ir.getDoubleTy() : ir.getFloatTy(), count)) {}

    // Constants of the format.
    u64 least_normal() const { return bits == 64 ? 0x0010000000000000 : 0x00800000; }
    u64 invalid() const { return bits == 64 ? 0x7FF8000000000000 : 0x7FC00000; }        // POWER's, x86's has the sign too
    Value *all(u64 v) const { return llvm::ConstantInt::get(numbers, v); }

    Value *repeated(Value *v) const {                    // lane 0 in all
        return f.shuffle(v, v, llvm::SmallVector<int, 4>(count, 0));
    }
    // The operands, as the translation that is being written calculates with them: for the careful one all lanes as integers,
    // for the quick one as floating point, and a double by itself.
    Value *ready(Value *v) const {
        if (quick)
            return scalar ? all_of_it->first(v, bits) : ir.CreateBitCast(v, floats);
        if (!v->getType()->isVectorTy())
            return ir.CreateVectorSplat(count, v);
        v = f.as(v, ir.getIntNTy(bits));
        return scalar ? repeated(v) : v;
    }
    Value *first() const { return ready(f.xmm(to.reg)); }
    // "The address of a 128-bit packed memory operand must be aligned on a 16-byte boundary", p. 260 and 276; #GP, p. 3395
    Value *second() const {
        if (from.kind != memory)
            return ready(f.xmm(from.reg));
        if (all_of_it)
            all_of_it->close();
        Value *at = f.address(from);
        if (!scalar)
            f.trap_if(ir.CreateNot(f.test_aligned(at, 16)), general_protection_fault);
        Value *v = f.guest_load(at, scalar ? bits : 128);
        return ready(all_of_it ? all_of_it->open(v) : v);
    }
    outcome set(Value *v) const {
        if (scalar)                                      // the upper lanes of the destination stay
            v = f.insert(f.as(f.xmm(to.reg), v->getType()->getScalarType()), v->getType()->isVectorTy() ? f.extract(v, 0) : v, 0);
        f.set_xmm(to.reg, f.as_xmm(v));
        return outcome::translated;
    }

    // Numbers without a sign, for the tests: twice the magnitude, less 1. Of a denormal number it is below bound(), of zero it
    // is the largest there is. All tests are brought to "below bound()", so that one compare does them all.
    Value *bound() const { return all(2 * least_normal() - 1); }
    Value *twice(Value *v) const { return ir.CreateShl(v, 1); }
    Value *least(Value *a, Value *b) const { return ir.CreateBinaryIntrinsic(on::umin, a, b); }
    Value *denormal(Value *a, Value *b) const {
        return least(ir.CreateAdd(twice(a), all(~u64{0})), ir.CreateAdd(twice(b), all(~u64{0})));
    }
    Value *any_below(Value *v, Value *limit) const {     // one instruction, its answer in CR6; 1 is "not in no lane"
        return ir.CreateIsNotNull(ir.CreateIntrinsic(bits == 64 ? on::ppc_altivec_vcmpgtud_p : on::ppc_altivec_vcmpgtuw_p,
                                                     {f.number(32, 1), limit, v}));
    }

    // `make` gives the result inline, and a test for the lanes where it is not x86's; `routine` gives it always.
    struct made {
        Value *result, *wrong;
    };
    template <typename F, typename G> Value *either(bool by_mode, F make, G routine) const {
        BasicBlock *seldom = f.new_block(), *quick = f.new_block(), *end = f.new_block();
        llvm::MDNode *unlikely = llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights();
        if (by_mode) {
            Value *mode = ir.CreateAnd(f.field(offsetof(state, mxcsr), ir.getInt64Ty()), f.number(64, mxcsr_mode));
            ir.CreateCondBr(ir.CreateICmpNE(mode, f.number(64, mxcsr_ordinary)), seldom, quick, unlikely);
        } else {
            ir.CreateBr(quick);
        }
        ir.SetInsertPoint(quick);
        made m = make();
        quick = ir.GetInsertBlock();
        ir.CreateCondBr(m.wrong, seldom, end, unlikely);

        ir.SetInsertPoint(seldom);
        Value *other = routine();
        if (by_mode) {                                   // an unmasked exception
            Value *mxcsr = f.field(offsetof(state, mxcsr), ir.getInt64Ty());
            f.set_field(offsetof(state, mxcsr), ir.CreateAnd(mxcsr, f.number(64, mxcsr_raise - 1)));
            f.trap_if(ir.CreateICmpUGE(mxcsr, f.number(64, mxcsr_raise)), simd_floating_point);
        }
        seldom = ir.GetInsertBlock();
        ir.CreateBr(end);

        ir.SetInsertPoint(end);
        llvm::PHINode *v = ir.CreatePHI(m.result->getType(), 2);
        v->addIncoming(m.result, quick);
        v->addIncoming(other, seldom);
        return v;
    }
    template <typename F> outcome operation(u64 which, bool by_mode, Value *a, Value *b, F make) const {
        return set(either(by_mode, make, [&] {
            return ir.CreateBitCast(f.call_with_state("p18_sse_exact", f.xmm(0)->getType(),
                                                      {f.number(64, which | variant), f.as_xmm(a), f.as_xmm(b)}, false), numbers);
        }));
    }

    Value *calculated(sse_operation which, Value *a, Value *b) const {       // by the host, with its flags; a is not used by sqrt
        static const on::ID ids[] = {on::experimental_constrained_fadd, on::experimental_constrained_fsub,
                                     on::experimental_constrained_fmul, on::experimental_constrained_fdiv,
                                     on::experimental_constrained_sqrt};
        llvm::SmallVector<Value *, 2> v{b};
        if (which != sse_sqrt)
            v.insert(v.begin(), a);
        f.function->addFnAttr(llvm::Attribute::StrictFP);
        return ir.CreateConstrainedFPIntrinsic(ids[which], {b->getType()}, v, {}, "", nullptr, llvm::RoundingMode::Dynamic, llvm::fp::ebStrict);
    }
    // Two operands or one, of which the chain is told that they have to be usable.
    void usable(Value *a, Value *b) const {
        all_of_it->usable(a, all_of_it->often_zero(to));
        all_of_it->usable(b, all_of_it->often_zero(from));
    }
    outcome quick_arithmetic(sse_operation which) const {
        chain &c = *all_of_it;
        Value *b = second(), *a = which == sse_sqrt ? nullptr : first();
        Value *r = calculated(which, a, b);
        if (scalar && bits == 32)
            c.all_alike(r);
        switch (which) {
        case sse_div:
            c.quotient(a, b);
            c.shown(r);
            break;
        case sse_sqrt:
            c.root(b);
            c.shown(r);
            break;
        case sse_mul:
            c.product(r);
            [[fallthrough]];
        default:
            usable(a, b);                                // a sum is tested where it is an operand: a tiny one is exact
        }
        return set(r);
    }

    // add, sub, mul, div, sqrt. POWER8 keeps the order of NaN operands as x86 does; LLVM does only with strict operations.
    // Its own new NaN is found by its bits (with +infinity and the largest numbers, which do no harm).
    outcome arithmetic(sse_operation which) const {
        if (quick)
            return quick_arithmetic(which);
        const bool root = which == sse_sqrt;
        Value *b = second(), *a = root ? b : first();
        return operation(which, true, a, b, [&] {
            Value *r = ir.CreateBitCast(calculated(which, ir.CreateBitCast(a, floats), ir.CreateBitCast(b, floats)), numbers);
            Value *w = root ? ir.CreateAdd(twice(b), all(~u64{0})) : denormal(a, b);
            w = least(w, ir.CreateXor(r, all(invalid())));
            // A product or quotient may be tiny and rounded, which sets UE by rules of x86's own: any that is 0 or near the
            // least normal number, unless an operand is 0. Sums that are tiny are exact.
            if (which == sse_mul || which == sse_div) {
                Value *zero = ir.CreateSExt(ir.CreateICmpEQ(least(twice(a), twice(b)), all(0)), numbers);
                w = least(w, ir.CreateOr(ir.CreateAnd(r, all(~(u64{1} << (bits - 1)))), zero));
            }
            return made{r, any_below(w, bound())};
        });
    }

    // Comparisons: the inline ones see no NaN and no denormal number. Of a NaN, 2^n - 1 less twice the magnitude is below
    // bound() too.
    Value *unlike(Value *a, Value *b) const {
        Value *nan = ir.CreateNot(ir.CreateBinaryIntrinsic(on::umax, twice(a), twice(b)));
        return any_below(least(denormal(a, b), nan), bound());
    }
    // One instruction, and as inline assembly: the intrinsics count as free of effects, so LLVM would move them past a fault or
    // stmxcsr, and it takes strict vector comparisons apart into scalar ones.
    Value *compared(const char *relation, Value *a, Value *b) const {
        auto *type = llvm::FunctionType::get(numbers, {numbers, numbers}, false);
        const std::string text = std::string("xvcmp") + relation + (bits == 64 ? "dp" : "sp") + " ${0:x},${1:x},${2:x}";
        llvm::CallInst *c = ir.CreateCall(type, llvm::InlineAsm::get(type, text, "=^wa,^wa,^wa", true), {a, b});
        c->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());
        c->addFnAttr(llvm::Attribute::NoUnwind);
        c->addFnAttr(llvm::Attribute::WillReturn);
        return c;
    }

    // For the quick translation: the operands of a comparison in all lanes, as integers. They have to be usable. That may as
    // well be so of a zero register, against which numbers are often compared.
    std::pair<Value *, Value *> comparable() const {
        Value *b = second(), *a = first();
        all_of_it->usable(a, true);
        all_of_it->usable(b, true);
        auto lanes = [&](Value *v) { return ir.CreateBitCast(v->getType()->isVectorTy() ? v : all_of_it->in_both(v), numbers); };
        return {lanes(a), lanes(b)};
    }

    // "minps", "maxps": the second operand unless the first is less (greater), p. 1308, 1297
    Value *better(bool most, Value *a, Value *b) const {
        Value *mask = most ? compared("gt", a, b) : compared("gt", b, a);
        return ir.CreateOr(ir.CreateAnd(mask, a), ir.CreateAnd(ir.CreateNot(mask), b));
    }
    outcome chosen(bool most) const {
        if (quick) {
            auto [a, b] = comparable();
            Value *r = ir.CreateBitCast(better(most, a, b), floats);
            if (scalar)
                all_of_it->all_alike(r);
            all_of_it->shown(r);
            return set(r);
        }
        Value *b = second(), *a = first();
        return operation(most ? sse_max : sse_min, true, a, b, [&] { return made{better(most, a, b), unlike(a, b)}; });
    }
    Value *mask(u32 predicate, Value *a, Value *b) const {       // of no NaN
        Value *v = nullptr;
        switch (predicate & 3) {
        case 0: v = compared("eq", a, b); break;
        case 1: v = compared("gt", b, a); break;
        case 2: v = compared("ge", b, a); break;
        default: v = all(0);                             // unordered: of a NaN only
        }
        return predicate & 4 ? ir.CreateNot(v) : v;
    }
    outcome compare() const {
        const u32 predicate = i.operands[2].value & 7;   // the other bits are not looked at without VEX, p. 880
        if (quick) {
            auto [a, b] = comparable();
            set(ir.CreateBitCast(mask(predicate, a, b), floats));
        } else {
            Value *b = second(), *a = first();
            operation(sse_compare + predicate, true, a, b, [&] { return made{mask(predicate, a, b), unlike(a, b)}; });
        }
        if (all_of_it && (predicate & 3) == 3)           // of a NaN more than its sign is wrong until the tests are made
            all_of_it->next_segment();
        return outcome::translated;
    }
    outcome quickly_ordered() const {
        Value *b = second(), *a = first();
        all_of_it->usable(a, true);
        all_of_it->usable(b, true);
        auto number = [&](Value *v) { return v->getType()->isVectorTy() ? ir.CreateFPExt(f.extract(v, 0), ir.getDoubleTy()) : v; };
        llvm::CallInst *c = chain::compared(ir, "xscmpudp ", 7, true, number(a), number(b));
        auto flag = [&](u32 n, u32 at) { return ir.CreateShl(ir.CreateZExt(ir.CreateExtractValue(c, n), ir.getInt64Ty()), at); };
        f.set_eflags(ir.CreateOr(flag(0, at_cf), flag(2, at_zf)), six_flags);
        return outcome::translated;
    }
    outcome ordered(bool every_nan) const {              // comis, ucomis: CF, PF, ZF; OF, SF and AF are 0
        if (quick)
            return quickly_ordered();
        Value *b = second(), *a = first();
        const u64 which = sse_compare | (every_nan ? 1 : 0) | variant;
        Value *word = either(true, [&] {
            Value *x = f.extract(ir.CreateBitCast(a, floats), 0), *y = f.extract(ir.CreateBitCast(b, floats), 0);
            f.function->addFnAttr(llvm::Attribute::StrictFP);
            auto is = [&](llvm::CmpInst::Predicate p) {
                return ir.CreateZExt(ir.CreateConstrainedFPCmp(on::experimental_constrained_fcmp, p, x, y, "",
                                                               llvm::fp::ebStrict), ir.getInt64Ty());
            };
            Value *less = is(llvm::CmpInst::FCMP_OLT), *equal = is(llvm::CmpInst::FCMP_OEQ);
            return made{ir.CreateOr(ir.CreateShl(less, at_cf), ir.CreateShl(equal, at_zf)), unlike(a, b)};
        }, [&] {
            return f.call_with_state("p18_sse_ordered", ir.getInt64Ty(), {f.number(64, which), f.as_xmm(a), f.as_xmm(b)}, false);
        });
        f.set_eflags(word, six_flags);
        return outcome::translated;
    }

    // rcp, rsqrt: within 1.5 * 2^-12, p. 1827, 1883; vrefp and vrsqrtefp are within 2^-12, ISA PDF p. 334, and leave FPSCR alone.
    // Inline where operand and result are normal numbers. Neither looks at MXCSR.
    outcome estimate(bool root) const {
        Value *b = second();
        return operation(root ? sse_rsqrt : sse_rcp, false, b, b, [&] {
            const u64 low = root ? 0x00800000 : 2 * 0x00800000, high = root ? 0x7F800000 : 2 * 0x7E000000u;
            Value *v = ir.CreateIntrinsic(root ? on::ppc_altivec_vrsqrtefp : on::ppc_altivec_vrefp, {ir.CreateBitCast(b, floats)});
            // below `low` it wraps round and is large: not below high - low
            Value *x = ir.CreateNot(ir.CreateSub(root ? b : twice(b), all(low)));
            return made{ir.CreateBitCast(v, numbers), any_below(x, all(0xFFFFFFFF - (high - low) + 1))};
        });
    }
};

}  // namespace

outcome lift_sse_fp(frame &f, const insn &i) {
    auto as = [&](u32 bits, bool scalar) { return sse_fp(f, i, bits, scalar); };
    switch (i.op) {
#define FORMS(name, what) \
    case op_##name##ps: return as(32, false).what; \
    case op_##name##pd: return as(64, false).what; \
    case op_##name##ss: return as(32, true).what; \
    case op_##name##sd: return as(64, true).what;
    FORMS(add, arithmetic(sse_add))
    FORMS(sub, arithmetic(sse_sub))
    FORMS(mul, arithmetic(sse_mul))
    FORMS(div, arithmetic(sse_div))
    FORMS(sqrt, arithmetic(sse_sqrt))
    FORMS(min, chosen(false))
    FORMS(max, chosen(true))
    FORMS(cmp, compare())
#undef FORMS
    case op_ucomiss: return as(32, true).ordered(false);
    case op_ucomisd: return as(64, true).ordered(false);
    case op_comiss: return as(32, true).ordered(true);
    case op_comisd: return as(64, true).ordered(true);
    case op_rcpps: return as(32, false).estimate(false);
    case op_rcpss: return as(32, true).estimate(false);
    case op_rsqrtps: return as(32, false).estimate(true);
    case op_rsqrtss: return as(32, true).estimate(true);
    case op_ldmxcsr: {                                   // reserved bits: #GP, and flags up but not masked raise nothing, p. 258
        Value *v = f.ir.CreateZExt(f.read(i.operands[0]), f.ir.getInt64Ty());
        f.trap_if(f.ir.CreateICmpUGT(v, f.number(64, 0xFFFF)), general_protection_fault);
        f.set_field(offsetof(state, mxcsr), v);
        f.call_with_state("p18_mxcsr_enter", f.ir.getVoidTy(), {}, false);
        f.look_at_mode();
        return outcome::translated;
    }
    case op_stmxcsr: {
        Value *at = f.address(i.operands[0]);
        f.guest_store(at, f.ir.CreateTrunc(f.call_with_state("p18_mxcsr_leave", f.ir.getInt64Ty(), {}, false), f.ir.getInt32Ty()));
        return outcome::translated;
    }
    default: return outcome::not_translated;
    }
}

}  // namespace p18
