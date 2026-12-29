// The family `floats` of forms.tsv, and the floating point among `vectors`. "ISA" is the Power ISA 2.07B, by the pages of its PDF.
//
// Each instruction is translated in two ways (run.cpp). The careful one is a call of p18_arm64_exact. The quick one holds in the
// ordinary mode (exact.h), where POWER8's operation gives Arm's result and raises Arm's flags but in few cases, which are found by a
// compare, before the operation where it would raise a flag that Arm does not, and go to the same routine:
//   - of two NaNs POWER8 returns the first (ISA p. 149), Arm the first signaling one, else the first quiet one. So an operation
//     whose second number may be a signaling NaN looks whether its result is a NaN; what an operation gave is none. With three numbers
//     the order is another one altogether, so a fused operation always looks;
//   - the products of 0 and infinity that are 2 or 1.5 for Arm;
//   - rounding to a whole number: POWER8 rounds to the even one only by the current mode, and then raises inexact, and in its four fixed
//     ways it does not raise it.
//
// How numbers are held: a double by itself, a single one in all four lanes, so that vector instructions, which keep the 32 bits as they
// are, do scalar operations too and the other lanes raise nothing of their own. Of a 64-bit vector the lower half stands in both halves.
//
// Half precision, of which POWER8 has nothing, is calculated in single precision: 24 bits are enough that rounding twice gives what
// rounding once does for sum, product, quotient and root of numbers of 11 bits. A fused operation is rounded wrongly only where the
// single result lies right in the middle of two halves, which is looked at. narrow() rounds with the host's rounding and flags.
#include <llvm/IR/IntrinsicsPowerPC.h>
#include <llvm/IR/MDBuilder.h>

#include "frame.h"

namespace p18::arm64 {
namespace {

using llvm::BasicBlock;
using llvm::Value;
namespace on = llvm::Intrinsic;
using values = std::vector<Value *>;

u32 log_of(u32 bits) { return u32(__builtin_ctz(bits)) - 3; }

struct floating {
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    const u32 bits;                                      // of a number
    exact::request q{};                                  // the instruction for the routine
    BasicBlock *seldom = nullptr;                        // where the routine does it instead

    floating(frame &f, const insn &i) : f(f), i(i), ir(f.ir), bits(i.lane) {
        q.lane = log_of(bits);
        q.rd = i.rd == zero ? 0 : i.rd, q.rn = i.rn == zero ? 31 : i.rn, q.rm = i.rm & 31, q.ra = i.ra & 31;
        q.whole = i.whole, q.scalar = i.scalar;
        if (i.layout == layout_asimdelem || i.layout == layout_asisdelem)
            q.by_element = true, q.element = i.element;
        f.function->addFnAttr(llvm::Attribute::StrictFP);
    }

    // types and values

    llvm::Type *number_type(u32 b) const { return b == 64 ? ir.getDoubleTy() : ir.getFloatTy(); }
    static u32 width(Value *v) { return v->getType()->getScalarSizeInBits(); }
    Value *integers(Value *v) const { return f.as(v, ir.getIntNTy(width(v))); }
    Value *floats(Value *v) const { return f.as(v, number_type(width(v))); }
    Value *every(Value *like, u64 v) const { return f.every(width(like), v); }
    Value *constant(llvm::Type *t, double v) const { return llvm::ConstantFP::get(t, v); }
    static u64 sign_of(u32 b) { return u64{1} << (b - 1); }
    static u32 fraction_of(u32 b) { return b == 64 ? 52 : 23; }
    static u64 power(u32 b, s64 e) { return u64(e + (b == 64 ? 1023 : 127)) << fraction_of(b); }           // the bits of 2^e
    static u64 infinity(u32 b) { return power(b, b == 64 ? 1024 : 128); }

    // A register as the numbers an operation takes: double, or <2 x double>, or <4 x float>, one or for eight halves two
    Value *single(u32 r) const {
        Value *&all = f.facts[r].all;
        if (!all)
            all = floats(f.repeated(f.lanes(r, 32), 0));
        return all;
    }
    values split(Value *v) const {                       // the lanes of a whole register, as far as the instruction takes them
        if (bits == 16)
            return i.whole ? values{widen(v, 0), widen(v, 4)} : values{widen(v, 0)};
        return {floats(v)};
    }
    values taken(u32 r) const {
        if (i.scalar && bits == 64)
            return {f.extract(f.as(f.v(r), ir.getDoubleTy()), 0)};
        if (i.scalar && bits == 32)
            return {single(r)};
        return split(f.taken(i, f.lanes(r, bits), bits));
    }
    values second() const {
        if (!q.by_element)
            return taken(i.rm);
        Value *v = f.lanes(i.rm, bits);
        if (i.scalar && bits == 64)
            return {f.extract(f.as(v, ir.getDoubleTy()), i.element)};
        return split(f.repeated(v, i.element));
    }
    Value *as_vector(Value *v) const { return v->getType()->isVectorTy() ? v : ir.CreateVectorSplat(2, v); }

    // What a register is given: numbers as taken() has them, then in the low lane or all of them
    outcome store(Value *v, bool quiet = true) const {
        const u32 r = i.rd;
        if (!v->getType()->isVectorTy()) {
            f.set_v(r, f.insert(f.as(f.nothing(64), v->getType()), v, 0));
        } else {
            f.set_v(r, f.given(i, integers(v)));
            if (i.scalar && width(v) == 32)
                f.facts[r].all = floats(v);
        }
        if (quiet)
            f.facts[r].quiet = 1u << log_of(width(v));
        return outcome::translated;
    }

    // the way to the routine

    void refuse_if(Value *when) {
        if (!seldom)
            seldom = f.new_block();
        BasicBlock *good = f.new_block();
        ir.CreateCondBr(when, seldom, good, llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights());
        ir.SetInsertPoint(good);
    }
    // `quick`, or what `other` makes after the routine was called
    template <typename F> Value *finish(Value *quick, F other) {
        if (!seldom)
            return quick;
        BasicBlock *here = ir.GetInsertBlock(), *end = f.new_block();
        ir.CreateBr(end);
        ir.SetInsertPoint(seldom);
        Value *v = other();
        BasicBlock *there = ir.GetInsertBlock();
        ir.CreateBr(end);
        ir.SetInsertPoint(end);
        llvm::PHINode *both = ir.CreatePHI(quick->getType(), 2);
        both->addIncoming(quick, here), both->addIncoming(v, there);
        seldom = nullptr;
        return both;
    }
    outcome done(Value *quick, bool quiet = true) {      // for a vector register
        Value *v = finish(quick, [&]() -> Value * {
            Value *now = f.exact_vector(q);
            if (!quick->getType()->isVectorTy())
                return f.extract(f.as(now, quick->getType()), 0);
            now = f.as(now, quick->getType()->getScalarType());
            return i.scalar ? f.repeated(now, 0) : now;
        });
        return store(v, quiet);
    }
    outcome by_routine() const {
        f.exact_vector(q);
        return outcome::translated;
    }

    // instructions of the host

    Value *strict(on::ID id, llvm::ArrayRef<Value *> v) const {
        return ir.CreateConstrainedFPIntrinsic(id, {v[0]->getType()}, v, {}, "", nullptr, llvm::RoundingMode::Dynamic, llvm::fp::ebStrict);
    }
    Value *add(Value *a, Value *b) const { return strict(on::experimental_constrained_fadd, {a, b}); }
    Value *subtract(Value *a, Value *b) const { return strict(on::experimental_constrained_fsub, {a, b}); }
    Value *multiply(Value *a, Value *b) const { return strict(on::experimental_constrained_fmul, {a, b}); }
    Value *fused(Value *a, Value *b, Value *c) const { return strict(on::experimental_constrained_fma, {a, b, c}); }        // a * b + c
    // One that may raise a flag, by its name, so that LLVM keeps it in its place.
    Value *raising(const std::string &name, llvm::Type *result, llvm::ArrayRef<Value *> v) const {
        std::string text = name + " ${0:x}", constraints = result->isVectorTy() ? "=^wa" : "=^ws";
        std::vector<llvm::Type *> types;
        for (size_t k = 0; k < v.size(); k++) {
            text += ",${" + std::to_string(k + 1) + ":x}";
            constraints += v[k]->getType()->isVectorTy() ? ",^wa" : ",^ws";
            types.push_back(v[k]->getType());
        }
        auto *type = llvm::FunctionType::get(result, types, false);
        llvm::CallInst *c = ir.CreateCall(type, llvm::InlineAsm::get(type, text, constraints, true), v);
        c->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());
        c->setDoesNotThrow();
        c->addFnAttr(llvm::Attribute::WillReturn);
        return c;
    }
    // The name of an instruction for the shape of a number: "xs" .. "dp", "xv" .. "dp", "xv" .. "sp"
    static std::string named(Value *like, const std::string &what) {
        const bool vector = like->getType()->isVectorTy();
        const size_t cut = what.find('*');
        const std::string kind = width(like) == 64 ? "dp" : "sp";
        return (vector ? "xv" : "xs") + (cut == std::string::npos ? what + kind : what.substr(0, cut) + (kind == "dp" ? "rdp" : "rsp") + what.substr(cut + 1));
    }
    Value *same(const std::string &what, llvm::ArrayRef<Value *> v) const { return raising(named(v[0], what), v[0]->getType(), v); }

    // tests: i1, true when it is so in any lane

    Value *any_above(Value *v, Value *limit) const {     // numbers without a sign
        return ir.CreateIsNotNull(ir.CreateIntrinsic(width(v) == 64 ? on::ppc_altivec_vcmpgtud_p : on::ppc_altivec_vcmpgtuw_p, {ir.getInt32(1), v, limit}));
    }
    Value *any(Value *mask) const { return any_above(mask, f.nothing(width(mask))); }
    // A plain compare LLVM may do in both halves of the register a double was taken from, where another number would raise its flag.
    Value *unordered(Value *a, Value *b) const {
        return ir.CreateConstrainedFPCmp(on::experimental_constrained_fcmp, llvm::CmpInst::FCMP_UNO, a, b, "", llvm::fp::ebStrict);
    }
    Value *is_nan(Value *v) const {                      // of what an operation gave, which raises nothing
        if (!v->getType()->isVectorTy())
            return unordered(v, v);
        return ir.CreateIsNotNull(ir.CreateIntrinsic(width(v) == 64 ? on::ppc_vsx_xvcmpeqdp_p : on::ppc_vsx_xvcmpeqsp_p, {ir.getInt32(3), v, v}));
    }
    // Whether a number is not below a power of 2, or a NaN; without `both_signs` also when it has a sign.
    Value *beyond(Value *v, u64 limit, bool both_signs) const {
        const u32 b = width(v);
        if (!v->getType()->isVectorTy()) {
            Value *x = ir.CreateBitCast(v, ir.getInt64Ty());
            return ir.CreateICmpUGE(both_signs ? ir.CreateAnd(x, f.number(64, sign_of(b) - 1)) : x, f.number(64, limit));
        }
        Value *x = integers(v);
        return any_above(both_signs ? ir.CreateAnd(x, every(x, sign_of(b) - 1)) : x, every(x, limit - 1));
    }
    Value *either_beyond(Value *a, Value *b, u64 limit) const {
        if (!a->getType()->isVectorTy())
            return ir.CreateOr(beyond(a, limit, true), beyond(b, limit, true));
        Value *x = ir.CreateShl(integers(a), 1), *y = ir.CreateShl(integers(b), 1);
        return any_above(ir.CreateBinaryIntrinsic(on::umax, x, y), every(x, 2 * limit - 1));
    }
    Value *mask(const char *relation, Value *a, Value *b) const {        // a compare as lanes of ones
        return integers(raising(std::string("xvcmp") + relation + (width(a) == 64 ? "dp" : "sp"), a->getType(), {a, b}));
    }
    Value *magnitude(Value *v) const { return ir.CreateUnaryIntrinsic(on::fabs, v); }

    // half precision

    // Four halves, from lane `from` on, as single numbers. 2^112 makes up for the difference of the exponents, and turns the
    // denormal ones, which are denormal single numbers at first, into normal ones; it raises nothing, since it is exact.
    Value *widen(Value *v, u32 from) const {
        v = f.as(v, ir.getInt16Ty());
        int at[8];
        for (int k = 0; k < 8; k++)
            at[k] = k & 1 ? int(from) + k / 2 : 8;
        Value *high = f.as(f.shuffle(v, f.nothing(16), at), ir.getInt32Ty()), *part = ir.CreateAnd(ir.CreateLShr(high, 3), f.every(32, 0x0FFFE000));
        Value *number = integers(multiply(floats(part), constant(f.as(high, ir.getFloatTy())->getType(), 0x1p112)));
        Value *top = ir.CreateAnd(ir.CreateSExt(ir.CreateICmpUGT(part, f.every(32, 0x0F7FFFFF)), part->getType()), f.every(32, 0x7F800000));
        return floats(ir.CreateOr(ir.CreateOr(number, top), ir.CreateAnd(high, f.every(32, 0x80000000))));
    }
    // Numbers, single or double, as halves, each in a lane of the same width. What is not finite, too large or tiny goes to the
    // routine. The sum with a power of 2 whose last bit is the half's last bit rounds by the host's rounding and raises inexact, and has
    // the fraction, with the hidden bit, as its lowest bits.
    Value *narrow(Value *v) {
        v = as_vector(v);
        const u32 w = width(v), fraction = fraction_of(w), less = fraction - 10;
        const u64 least = power(w, -14), most = power(w, 15) | u64{0x3FF} << less;
        Value *x = integers(v), *a = ir.CreateAnd(x, every(x, sign_of(w) - 1)), *sign = ir.CreateAnd(x, every(x, sign_of(w)));
        Value *large = ir.CreateICmpUGT(a, every(x, most)), *tiny = ir.CreateICmpULT(ir.CreateAdd(a, every(x, ~u64{0})), every(x, least - 1));
        refuse_if(any(ir.CreateSExt(ir.CreateOr(large, tiny), x->getType())));
        Value *e = ir.CreateBinaryIntrinsic(on::umax, ir.CreateAnd(a, every(x, infinity(w))), every(x, least));
        Value *unit = ir.CreateOr(ir.CreateAdd(e, every(x, u64{less} << fraction)), sign);
        Value *sum = ir.CreateAnd(integers(add(v, floats(unit))), every(x, 0xFFF));
        // shifted before `least` is taken away: the difference of a maximum and one of its numbers LLVM would make with saturation, and set QC
        return ir.CreateOr(ir.CreateAdd(ir.CreateSub(ir.CreateLShr(e, less), every(x, least >> less)), sum), ir.CreateLShr(sign, w - 16));
    }
    Value *packed(const values &v) const {               // the lowest 16 bits of each lane, from the first on
        Value *a = f.as(v[0], ir.getInt16Ty()), *b = v.size() > 1 ? f.as(v[1], ir.getInt16Ty()) : a;
        const u32 step = width(v[0]) / 16, of_each = 8 / step;
        int at[8];
        for (u32 k = 0; k < 8; k++)
            at[k] = int(k % of_each * step + (k / of_each % 2 ? 8 : 0));
        return f.shuffle(a, b, at);
    }
    Value *joined(values v) {                            // the results of split() numbers
        if (bits != 16)
            return v[0];
        for (Value *&x : v)
            x = narrow(x);
        return packed(v);
    }

    // operations

    bool may_differ() const { return (q.by_element || i.rm != i.rn) && !(f.facts[i.rm].quiet >> log_of(bits) & 1); }

    // One on numbers of one shape. `looks`: whether it has to find the NaNs that are not Arm's; half precision finds all by itself.
    Value *operation(exact::operation op, Value *a, Value *b, bool looks) {
        const u32 w = width(a);
        llvm::Type *t = a->getType();
        Value *r;
        switch (op) {
        case exact::add: r = add(a, b); break;
        case exact::sub: r = subtract(a, b); break;
        case exact::div: r = strict(on::experimental_constrained_fdiv, {a, b}); break;
        case exact::difference: r = subtract(a, b); break;
        case exact::max_number:
        case exact::min_number:                          // a quiet NaN gives way to a number, as for Arm; two of them, and a signaling one, are seen
            r = same(op == exact::max_number ? "max" : "min", {a, b});
            looks = bits != 16;
            break;
        case exact::max:
        case exact::min:
            if (w == 32) {                               // the older vector unit's gives a NaN for each and raises nothing
                r = ir.CreateIntrinsic(op == exact::max ? on::ppc_altivec_vmaxfp : on::ppc_altivec_vminfp, {a, b});
                looks = bits != 16;
                break;
            }
            refuse_if(t->isVectorTy() ? either_beyond(a, b, infinity(w) + 1) : unordered(a, b));
            return same(op == exact::max ? "max" : "min", {a, b});
        case exact::mul_extended:
            refuse_if(either_beyond(a, b, infinity(w)));
            return multiply(a, b);
        case exact::reciprocal_step:
            refuse_if(either_beyond(a, b, infinity(w)));
            return fused(ir.CreateFNeg(a), b, constant(t, 2));
        case exact::root_step:                           // the product stays far below what the half of the sum may reach
            refuse_if(either_beyond(a, b, power(w, w == 64 ? 510 : 62)));
            return multiply(fused(ir.CreateFNeg(a), b, constant(t, 3)), constant(t, 0.5));
        default: r = multiply(a, b);
        }
        if (looks)
            refuse_if(is_nan(r));
        return r;
    }

    // The end of fabd and fnmul: the sign, once the number is rounded
    Value *with_sign_of(exact::operation op, Value *v) const {
        if (op != exact::difference && op != exact::negated_mul)
            return v;
        if (bits != 16)
            return op == exact::difference ? magnitude(v) : ir.CreateFNeg(v);
        return op == exact::difference ? ir.CreateAnd(v, f.every(16, 0x7FFF)) : ir.CreateXor(v, f.every(16, 0x8000));
    }

    outcome two(exact::operation op) {
        q.op = op;
        if (f.careful)
            return by_routine();
        const bool looks = bits != 16 && may_differ();
        values a = taken(i.rn), b = second(), r;
        for (size_t k = 0; k < a.size(); k++)
            r.push_back(operation(op, a[k], b[k], looks));
        return done(with_sign_of(op, joined(r)));
    }
    outcome pairs(exact::operation op) {
        q.op = op, q.pairs = true;
        if (f.careful)
            return by_routine();
        Value *n = f.lanes(i.rn, bits), *m = i.scalar ? n : f.lanes(i.rm, bits), *even, *odd;
        if (i.scalar) {
            even = f.repeated(n, 0), odd = f.repeated(n, 1);
        } else {
            const u32 count = 128 / bits, used = i.whole ? count : count / 2;
            std::vector<int> a(count), b(count);
            for (u32 k = 0; k < count; k++) {
                const u32 at = 2 * (k % used), from = at < used ? at : count + at - used;
                a[k] = int(from), b[k] = int(from + 1);
            }
            even = f.shuffle(n, m, a), odd = f.shuffle(n, m, b);
        }
        values x = split(even), y = split(odd), r;
        for (size_t k = 0; k < x.size(); k++)
            r.push_back(operation(op, x[k], y[k], bits != 16));
        return done(joined(r));
    }
    outcome across(exact::operation op) {                // fmaxv and its kin, four single numbers
        q.op = op, q.across = true;
        if (f.careful || bits == 16)
            return by_routine();
        Value *v = f.lanes(i.rn, 32);
        Value *r = operation(op, floats(f.shuffle(v, v, {0, 2, 0, 2})), floats(f.shuffle(v, v, {1, 3, 1, 3})), true);
        v = integers(r);
        r = operation(op, floats(f.repeated(v, 0)), floats(f.repeated(v, 1)), true);
        r = finish(r, [&] { return f.as(f.repeated(f.as(f.exact_vector(q), ir.getInt32Ty()), 0), ir.getFloatTy()); });
        f.set_v(i.rd, f.lowest(integers(r)));
        f.facts[i.rd] = {4, r};
        return outcome::translated;
    }

    void refuse_middle(const values &all) {              // fused sums that lie between two halves, where it matters what they lost
        for (Value *x : all) {
            Value *last = ir.CreateAnd(integers(x), f.every(32, 0x1FFF));
            refuse_if(any(ir.CreateSExt(ir.CreateICmpEQ(last, f.every(32, 0x1000)), last->getType())));
        }
    }
    // a + b * c, the product or the addend with its sign turned. Turned before, not after: a sum of 0 has the sign of the rounding.
    outcome fused_sum(u32 addend, bool negate_product, bool negate_addend) {
        q.op = exact::fused, q.ra = addend, q.negate_product = negate_product, q.negate_addend = negate_addend;
        if (f.careful)
            return by_routine();
        values a = taken(addend), b = taken(i.rn), c = second(), r;
        for (size_t k = 0; k < a.size(); k++)
            r.push_back(fused(negate_product ? ir.CreateFNeg(b[k]) : b[k], c[k], negate_addend ? ir.CreateFNeg(a[k]) : a[k]));
        if (bits == 16)
            refuse_middle(r);
        else
            refuse_if(is_nan(r[0]));
        return done(joined(r));
    }
    outcome fused_long(bool upper, bool negate) {        // fmlal, fmlsl: halves times halves to single numbers
        q.op = exact::fused_long, q.ra = i.rd, q.upper = upper, q.negate_product = negate;
        if (f.careful)
            return by_routine();
        const u32 from = upper ? i.whole ? 4 : 2 : 0;
        Value *n = f.lanes(i.rn, 16), *m = f.lanes(i.rm, 16);
        if (q.by_element)
            m = f.repeated(m, i.element);
        auto part = [&](Value *v) {                      // of two lanes, twice, so that nothing else is calculated
            return i.whole ? widen(v, from) : widen(f.repeated(f.as(v, ir.getInt32Ty()), from / 2), 0);
        };
        Value *x = part(n), *y = part(m), *a = floats(i.whole ? f.lanes(i.rd, 32) : f.as(f.repeated(f.v(i.rd), 0), ir.getInt32Ty()));
        Value *r = fused(negate ? ir.CreateFNeg(x) : x, y, a);
        refuse_if(is_nan(r));
        return done(r);
    }
    Value *turned(Value *v, bool swap, u32 even, u32 odd) const {        // neighbours change places; `even`, `odd`: whose sign is turned
        const u32 count = 128 / bits;
        std::vector<int> at(count);
        std::vector<llvm::Constant *> signs(count);
        for (u32 k = 0; k < count; k++) {
            at[k] = int(k ^ (swap ? 1 : 0));
            signs[f.lane(bits, k)] = f.number(bits, (k & 1 ? odd : even) ? sign_of(bits) : 0);
        }
        v = swap ? f.shuffle(v, v, at) : v;
        return even || odd ? ir.CreateXor(v, llvm::ConstantVector::get(signs)) : v;
    }
    outcome complex(bool adds) {                         // fcadd, fcmla
        q.op = adds ? exact::complex_add : exact::complex_fused, q.ra = i.rd, q.rotation = i.rotation;
        if (f.careful)
            return by_routine();
        const u32 turn = i.rotation;
        Value *n = f.taken(i, f.lanes(i.rn, bits), bits), *m = f.lanes(i.rm, bits);
        if (q.by_element)
            m = f.as(f.repeated(f.lanes(i.rm, 2 * bits), i.element), ir.getIntNTy(bits));
        m = f.taken(i, m, bits);
        values r;
        if (adds) {
            values x = split(n), y = split(turned(m, true, turn == 1, turn == 3));
            for (size_t k = 0; k < x.size(); k++)
                r.push_back(add(x[k], y[k]));
        } else {
            std::vector<int> at(128 / bits);
            for (size_t k = 0; k < at.size(); k++)
                at[k] = int((k & ~1u) + (turn & 1));
            Value *d = f.taken(i, f.lanes(i.rd, bits), bits);
            values x = split(f.shuffle(n, n, at)), y = split(turned(m, turn & 1, turn == 1 || turn == 2, turn >= 2)), z = split(d);
            for (size_t k = 0; k < x.size(); k++)
                r.push_back(fused(x[k], y[k], z[k]));
        }
        if (bits != 16)
            refuse_if(is_nan(r[0]));
        else if (!adds)
            refuse_middle(r);
        return done(joined(r));
    }

    // comparisons

    outcome compare(exact::operation op, bool with_zero, bool turn = false) {
        q.op = op, q.with_zero = with_zero, q.turned = turn;
        if (f.careful)
            return by_routine();
        auto numbers = [&](u32 r) { return split(f.taken(i, f.lanes(r, bits), bits)); };
        values a = numbers(i.rn), b = with_zero ? values(a.size(), llvm::Constant::getNullValue(a[0]->getType())) : numbers(i.rm), r;
        for (size_t k = 0; k < a.size(); k++) {
            Value *x = turn ? b[k] : a[k], *y = turn ? a[k] : b[k];
            if (op == exact::absolute_at_least || op == exact::absolute_greater)
                x = magnitude(x), y = magnitude(y);
            r.push_back(mask(op == exact::equal ? "eq" : op == exact::at_least || op == exact::absolute_at_least ? "ge" : "gt", x, y));
        }
        f.set_v(i.rd, f.given(i, bits == 16 ? packed(r) : r[0]));
        return outcome::translated;
    }
    void flags(bool with_zero, bool loud) {
        q.op = exact::flags, q.with_zero = with_zero, q.loud = loud;
        if (f.careful)
            return f.set_nzcv(f.exact_number(q));
        Value *a = taken(i.rn)[0], *b = with_zero ? nullptr : taken(i.rm)[0];
        // lane 1 of a single number is where the conversion to a double takes it from
        auto as_double = [&](Value *v) { return !v ? constant(ir.getDoubleTy(), 0) : v->getType()->isVectorTy() ? ir.CreateFPExt(f.extract(v, 1), ir.getDoubleTy()) : v; };
        auto word = [&](Value *v) -> Value * {
            return !v ? f.number(64, 0) : v->getType()->isVectorTy() ? f.extract(f.as_xmm(v), 0) : ir.CreateBitCast(v, ir.getInt64Ty());
        };
        llvm::CallInst *cr = frame::compared(ir, loud ? "xscmpodp " : "xscmpudp ", 7, true, as_double(a), as_double(b));
        f.set_flags_floats(cr, word(a), word(b), bits == 64 ? 64 : 32);
    }
    outcome compare_flags() {
        flags(i.word >> 3 & 1, i.op == op_fcmpe);
        return outcome::translated;
    }
    outcome compare_if() {                               // fccmp: nothing is compared, and no flag raised, where the condition is not so
        BasicBlock *is = f.new_block(), *is_not = f.new_block(), *end = f.new_block();
        ir.CreateCondBr(f.condition(i.condition), is, is_not);
        const auto known = f.facts;                      // what is made on one of the ways is not there after it
        ir.SetInsertPoint(is);
        flags(false, i.op == op_fccmpe);
        ir.CreateBr(end);
        ir.SetInsertPoint(is_not);
        f.set_nzcv(f.number(64, u64{i.nzcv} << at_v));
        ir.CreateBr(end);
        ir.SetInsertPoint(end);
        f.facts = known;
        return outcome::translated;
    }

    // to whole numbers

    // The nearest whole number, the even one of two: from the one that lies further from 0, which is right but in the middle.
    // Only for finite numbers, since infinity less itself would raise a flag.
    Value *nearest_even(Value *v) {
        Value *r = same("*i", {v}), *off = magnitude(subtract(r, v));
        if (!v->getType()->isVectorTy())
            refuse_if(ir.CreateConstrainedFPCmp(on::experimental_constrained_fcmp, llvm::CmpInst::FCMP_OEQ, off, constant(off->getType(), 0.5), "", llvm::fp::ebStrict));
        else
            refuse_if(any(ir.CreateSExt(ir.CreateICmpEQ(integers(off), every(v, power(width(v), -1))), integers(v)->getType())));
        return r;
    }
    void refuse_other_rounding() {                       // than to the nearest
        Value *mode = ir.CreateAnd(f.field(offsetof(state, fpcr), ir.getInt64Ty()), f.number(64, fpcr_rounding));
        refuse_if(ir.CreateICmpNE(mode, f.number(64, 0)));
    }
    outcome round(exact::rounding r, bool exactly) {
        q.op = exact::round_integral, q.round = r, q.loud = exactly;
        if (f.careful)
            return by_routine();
        values v = taken(i.rn), out;
        if (r == exact::by_mode && !exactly)
            refuse_other_rounding();
        for (Value *x : v) {
            if (r == exact::nearest_even || (r == exact::by_mode && !exactly)) {
                refuse_if(beyond(x, infinity(width(x)), true));
                out.push_back(nearest_even(x));
            } else
                out.push_back(same(r == exact::by_mode ? "*ic" : r == exact::upward ? "*ip" : r == exact::downward ? "*im" : r == exact::to_zero ? "*iz" : "*i", {x}));
        }
        return done(joined(out));
    }
    outcome round_within(u32 size, bool by_mode) {       // frint32z and its kin
        q.op = size == 32 ? exact::round_32 : exact::round_64, q.round = by_mode ? exact::by_mode : exact::to_zero;
        if (f.careful)
            return by_routine();
        Value *v = taken(i.rn)[0];
        refuse_if(beyond(v, power(width(v), size - 2), true));
        if (!by_mode)
            same("*ic", {v});                            // raises inexact where v has a fraction
        return done(same(by_mode ? "*ic" : "*iz", {v}));
    }
    llvm::Type *vector_of(u32 b) const { return f.nothing(b)->getType(); }
    Value *truncated(Value *v, u32 to, bool is_unsigned) const {         // to lanes of integers; a double's lies in lane 0
        const std::string name = std::string(v->getType()->isVectorTy() ? "xvcv" : "xscv") + (width(v) == 64 ? "dp" : "sp") + (is_unsigned ? "ux" : "sx") + (to == 64 ? "ds" : "ws");
        return raising(name, vector_of(to), {v});
    }

    // To an integer of `to` bits, in lanes. POWER8 gives the nearest number it can for one that does not fit, as Arm, but for a NaN
    // the least signed one. The other ways of rounding do not raise inexact, so the number itself is converted once more for that,
    // where it is certain to fit.
    Value *integer(Value *v, u32 to, bool is_unsigned, exact::rounding r, u32 fraction_bits) {
        const u32 w = width(v);
        if (r == exact::to_zero) {
            if (fraction_bits) {
                refuse_if(beyond(v, power(w, s64(to) - (is_unsigned ? 0 : 1) - fraction_bits), !is_unsigned));
                return truncated(multiply(v, constant(v->getType(), __builtin_ldexp(1, int(fraction_bits)))), to, is_unsigned);
            }
            Value *x = truncated(v, to, is_unsigned);
            if (is_unsigned)
                return x;
            if (!v->getType()->isVectorTy())             // a NaN: 0
                return f.as(ir.CreateSelect(unordered(v, v), f.nothing(64), f.as_xmm(x)), ir.getIntNTy(to));
            return f.as(ir.CreateAnd(f.as_xmm(x), f.as_xmm(mask("eq", v, v))), ir.getIntNTy(to));
        }
        refuse_if(beyond(v, power(w, s64(to) - (is_unsigned ? 1 : 2)), !is_unsigned));
        Value *whole = r == exact::nearest_even ? nearest_even(v) : same(r == exact::upward ? "*ip" : r == exact::downward ? "*im" : "*i", {v});
        Value *x = truncated(whole, to, is_unsigned);
        truncated(v, to, is_unsigned);
        return x;
    }
    outcome to_integer(bool is_unsigned, exact::rounding r) {
        const u32 fraction_bits = i.layout == layout_float2fix || i.layout == layout_asimdshf || i.layout == layout_asisdshf ? i.amount : 0;
        q.op = exact::to_integer, q.is_unsigned = is_unsigned, q.round = r, q.fraction_bits = fraction_bits;
        if (i.size) {
            q.general = true, q.other = log_of(i.size);
            Value *v;
            if (f.careful) {
                v = f.exact_number(q);
            } else {
                Value *x = integer(taken(i.rn)[0], i.size, is_unsigned, r, fraction_bits);
                v = finish(ir.CreateZExt(f.extract(x, 0), ir.getInt64Ty()), [&] { return f.exact_number(q); });
            }
            f.set_x(i.rd, ir.CreateTrunc(v, ir.getIntNTy(i.size)));
            return outcome::translated;
        }
        if (f.careful)
            return by_routine();
        values v = split(f.taken(i, f.lanes(i.rn, bits), bits)), out;
        for (Value *x : v) {
            if (bits == 16)                              // 32 bits are enough where the number fits 16
                refuse_if(beyond(x, power(32, is_unsigned ? 15 : 14), !is_unsigned));
            out.push_back(integer(x, bits == 16 ? 32 : bits, is_unsigned, r, fraction_bits));
            if (bits == 16 && fraction_bits)
                refuse_if(any_above(is_unsigned ? out.back() : ir.CreateAdd(out.back(), f.every(32, 0x8000)), f.every(32, 0xFFFF)));
        }
        Value *x = finish(bits == 16 ? packed(out) : out[0], [&] {
            Value *now = f.as(f.exact_vector(q), ir.getIntNTy(bits));
            return i.scalar ? f.repeated(now, 0) : now;
        });
        f.set_v(i.rd, f.given(i, x));
        return outcome::translated;
    }
    outcome javascript() {                               // fjcvtzs: modulo 2^32; Z where nothing was lost, not even the sign of 0
        q.op = exact::to_javascript, q.general = true;
        Value *all;
        if (f.careful) {
            all = f.exact_number(q);
        } else {
            Value *v = taken(i.rn)[0], *word = ir.CreateBitCast(v, ir.getInt64Ty());
            refuse_if(beyond(v, power(64, 31), true));
            Value *x = f.extract(f.as_xmm(truncated(v, 64, false)), 0);
            Value *back = ir.CreateBitCast(raising("xscvsxddp", ir.getDoubleTy(), {ir.CreateBitCast(x, ir.getDoubleTy())}), ir.getInt64Ty());
            Value *whole = ir.CreateShl(ir.CreateZExt(ir.CreateICmpEQ(back, word), ir.getInt64Ty()), 32);     // the bits: -0 is not 0
            all = finish(ir.CreateOr(ir.CreateAnd(x, f.number(64, 0xFFFFFFFF)), whole), [&] { return f.exact_number(q); });
        }
        f.set_x(i.rd, ir.CreateTrunc(all, ir.getInt32Ty()));
        f.set_nzcv(ir.CreateShl(ir.CreateAnd(ir.CreateLShr(all, 32), f.number(64, 1)), at_z));
        return outcome::translated;
    }

    // from integers

    Value *scaled(Value *v, u32 fraction_bits) const {   // exact
        return fraction_bits ? multiply(v, constant(v->getType(), __builtin_ldexp(1, -int(fraction_bits)))) : v;
    }
    outcome from_integer(bool is_unsigned) {
        const u32 fraction_bits = i.layout == layout_float2fix || i.layout == layout_asimdshf || i.layout == layout_asisdshf ? i.amount : 0;
        q.op = exact::from_integer, q.is_unsigned = is_unsigned, q.fraction_bits = fraction_bits;
        if (i.size)
            q.general = true, q.other = log_of(i.size);
        if (f.careful)
            return by_routine();
        if (i.size) {
            Value *x = f.x(i.rn, i.size);
            const bool top = is_unsigned && i.size == 64;
            x = is_unsigned ? ir.CreateZExt(x, ir.getInt64Ty()) : ir.CreateSExt(x, ir.getInt64Ty());
            if (bits == 16 && i.size == 64)              // a double holds it whole
                refuse_if(ir.CreateICmpUGE(top ? x : ir.CreateAdd(x, f.number(64, u64{1} << 52)), f.number(64, u64{1} << 53)));
            Value *v = ir.CreateBitCast(x, ir.getDoubleTy());
            if (bits == 32) {
                Value *word = raising(top ? "xscvuxdsp" : "xscvsxdsp", ir.getDoubleTy(), {v});
                Value *all = f.as(raising("xscvdpspn", f.as(f.nothing(32), ir.getFloatTy())->getType(), {word}), ir.getInt32Ty());
                return done(scaled(floats(f.repeated(all, 1)), fraction_bits));             // it is in the first word from the left
            }
            v = scaled(raising(top ? "xscvuxddp" : "xscvsxddp", ir.getDoubleTy(), {v}), fraction_bits);
            if (bits == 64)
                return done(v);
            return done(packed({narrow(v)}));
        }
        Value *n = f.taken(i, f.lanes(i.rn, bits), bits);
        const std::string name = std::string("xvcv") + (is_unsigned ? "ux" : "sx") + (bits == 64 ? "ddp" : "wsp");
        values parts;
        if (bits != 16) {
            parts.push_back(n);
        } else {
            for (u32 from = 0; from < (i.whole ? 8u : 4u); from += 4) {
                int at[8];
                for (int k = 0; k < 8; k++)
                    at[k] = k & 1 ? int(from) + k / 2 : 8;
                Value *x = f.as(f.shuffle(n, f.nothing(16), at), ir.getInt32Ty());
                parts.push_back(is_unsigned ? ir.CreateLShr(x, 16) : ir.CreateAShr(x, 16));
            }
        }
        for (Value *&x : parts)
            x = scaled(raising(name, floats(x)->getType(), {x}), fraction_bits);
        return done(joined(parts));
    }

    // between formats

    outcome convert(u32 to, bool vector) {               // fcvt; fcvtl and fcvtn, whose narrow lanes lie in the upper half with i.whole
        const u32 from = vector ? to > bits ? bits : 2 * bits : bits, narrow_bits = std::min(from, to);
        q.op = exact::convert, q.lane = log_of(from), q.other = log_of(to), q.upper = vector && i.whole;
        if (f.careful)
            return by_routine();
        Value *n = f.v(i.rn), *r;
        const u32 off = q.upper ? 64 / narrow_bits : 0;
        llvm::Type *singles = floats(f.nothing(32))->getType(), *doubles = f.as(f.nothing(64), ir.getDoubleTy())->getType();
        auto to_doubles = [&](Value *v) { return raising("xvcvspdp", doubles, {v}); };      // of the first word of each half: lanes 1 and 3
        if (from == 16) {
            Value *h = vector ? f.as(n, ir.getInt16Ty()) : f.repeated(f.as(n, ir.getInt16Ty()), 0);
            r = widen(h, off);
            refuse_if(is_nan_silently(r));
            if (to == 64)
                r = f.extract(to_doubles(r), 0);
        } else if (from == 32 && to == 64) {
            if (!vector) {
                r = f.extract(to_doubles(single(i.rn)), 0);
            } else {
                Value *w = f.as(n, ir.getInt32Ty());
                r = to_doubles(floats(f.shuffle(w, w, {int(off), int(off), int(off + 1), int(off + 1)})));
            }
        } else if (from == 64 && to == 32) {
            r = integers(vector ? raising("xvcvdpsp", singles, {f.as(n, ir.getDoubleTy())}) : raising("xscvdpsp", singles, {f.extract(f.as(n, ir.getDoubleTy()), 0)}));
            if (!vector) {
                r = floats(f.repeated(r, 1));
            } else {
                r = f.shuffle(r, r, {1, 3, 1, 3});
                return narrow_result(r);
            }
        } else {                                         // to halves
            Value *v = from == 64 ? f.extract(f.as(n, ir.getDoubleTy()), 0) : vector ? f.as(n, ir.getFloatTy()) : single(i.rn);
            r = packed({narrow(v)});
            if (vector) {
                r = finish(r, [&] {                      // the routine has set rd; its half is what counts here
                    Value *now = f.exact_vector(q);
                    return f.as(i.whole ? f.shuffle(now, now, {1, 1}) : now, ir.getInt16Ty());
                });
                return narrow_result(r);
            }
        }
        // the results fill the register, or are one number
        Value *v = finish(r, [&]() -> Value * {
            Value *now = f.exact_vector(q);
            if (!r->getType()->isVectorTy())
                return f.extract(f.as(now, r->getType()), 0);
            now = f.as(now, r->getType()->getScalarType());
            return vector ? now : f.repeated(now, 0);
        });
        if (!vector)
            return store(v);
        f.set_v(i.rd, v);
        f.facts[i.rd].quiet = 1u << log_of(to);
        return outcome::translated;
    }
    // A NaN among numbers that no operation gave: by its bits, for a signaling one would raise a flag.
    Value *is_nan_silently(Value *v) const { return beyond(v, infinity(width(v)) + 1, true); }
    outcome narrow_result(Value *v) const {              // two doublewords alike: into the lower half, or the upper one
        const u32 quiet = i.whole ? f.facts[i.rd].quiet : ~0u;
        f.set_v(i.rd, i.whole ? f.shuffle(f.v(i.rd), f.as_xmm(v), {0, 2}) : f.lower(v));
        f.facts[i.rd].quiet = quiet & 1u << log_of(width(v));
        return outcome::translated;
    }

    // one number

    outcome root() {
        q.op = exact::root;
        if (f.careful)
            return by_routine();
        values v = taken(i.rn);
        for (Value *&x : v)
            x = strict(on::experimental_constrained_sqrt, {x});
        return done(joined(v));
    }
    outcome sign(bool negate) const {                    // fneg, fabs: of the bits
        const frame::fact known = f.facts[i.rn];
        if (bits == 16) {
            Value *v = f.lanes(i.rn, 16);
            f.set_v(i.rd, f.given(i, negate ? ir.CreateXor(v, f.every(16, 0x8000)) : ir.CreateAnd(v, f.every(16, 0x7FFF))));
            f.facts[i.rd].quiet = known.quiet & 2;
            return outcome::translated;
        }
        Value *v = i.scalar && bits == 32 ? single(i.rn) : f.as(f.v(i.rn), number_type(bits));
        v = negate ? ir.CreateFNeg(v) : magnitude(v);
        store(v, false);
        f.facts[i.rd].quiet = known.quiet & 1u << log_of(bits);
        return outcome::translated;
    }
    // frecpe, frsqrte. Arm's tables hold the exact value for the middle of each interval of the operand's fraction, of 8 bits or of 7
    // with the exponent's last one, rounded to 8 bits. The older vector unit's estimate is within 2^-12 of it (ISA p. 334), and one
    // step of Newton's brings it within 2^-22; no entry lies nearer than 2^-18 to where rounding would give another one. That unit
    // raises no flags. Normal operands with normal results only, single precision.
    outcome estimate(exact::operation op) {
        q.op = op;
        if (f.careful || bits != 32 || op == exact::reciprocal_exponent)
            return by_routine();
        const bool of_root = op == exact::reciprocal_root;
        Value *v = taken(i.rn)[0], *x = integers(v);
        auto each = [&](u64 n) { return f.every(32, n); };
        // root: from 2^-126 on without a sign; reciprocal: from there to below 2^126
        Value *size = ir.CreateSub(of_root ? x : ir.CreateShl(x, 1), each(of_root ? 0x00800000 : 0x01000000));
        refuse_if(any_above(size, each(of_root ? 0x7EFFFFFF : 0xFBFFFFFF)));
        const u64 part = of_root ? 0x00FF0000 : 0x007F8000;
        Value *a = floats(ir.CreateOr(ir.CreateAnd(x, each(part)), each(of_root ? 0x3F008000 : 0x3F804000)));
        auto host = [&](on::ID id, llvm::ArrayRef<Value *> n) { return ir.CreateIntrinsic(id, n); };
        Value *y = host(of_root ? on::ppc_altivec_vrsqrtefp : on::ppc_altivec_vrefp, {a}), *less;
        if (of_root) {
            Value *half = floats(ir.CreateSub(integers(a), each(0x00800000)));
            Value *square = host(on::ppc_altivec_vmaddfp, {y, y, constant(y->getType(), -0.0)});
            less = host(on::ppc_altivec_vnmsubfp, {square, half, constant(y->getType(), 0.5)});
        } else {
            less = host(on::ppc_altivec_vnmsubfp, {a, y, constant(y->getType(), 1)});
        }
        y = integers(host(on::ppc_altivec_vmaddfp, {less, y, y}));
        // to 8 bits; then the exponent, that of 1 being in the constant
        Value *exponent = ir.CreateAnd(x, each(of_root ? 0x7F000000 : 0x7F800000));
        y = ir.CreateSub(ir.CreateAdd(y, each(0x4000 + (of_root ? u64{63} << 23 : u64{127} << 23))), of_root ? ir.CreateLShr(exponent, 1) : exponent);
        y = ir.CreateAnd(y, each(0xFFFF8000));
        if (!of_root)
            y = ir.CreateOr(y, ir.CreateAnd(x, each(0x80000000)));
        return done(floats(y));
    }

    // moves

    outcome move() const {
        const frame::fact known = f.facts[i.rn & 31];
        switch (i.layout) {
        case layout_floatimm:
            store(i.lane == 64 ? ir.CreateBitCast(f.number(64, u64(i.value)), ir.getDoubleTy()) : f.every(i.lane, u64(i.value)));
            return outcome::translated;
        case layout_floatdp1:
            f.set_v(i.rd, f.lowest(f.lanes(i.rn, bits)));
            f.facts[i.rd] = {known.quiet & 1u << log_of(bits), bits == 32 ? known.all : nullptr};
            return outcome::translated;
        default: break;
        }
        const bool from_general = i.word >> 16 & 1;
        if (i.element == 1) {                            // the upper half
            if (from_general)
                f.set_v(i.rd, f.insert(f.v(i.rd), f.x(i.rn), 1));
            else
                f.set_x(i.rd, f.extract(f.v(i.rn), 1));
        } else if (from_general) {
            f.set_v(i.rd, f.insert(f.nothing(64), ir.CreateZExt(f.x(i.rn, bits), ir.getInt64Ty()), 0));
        } else {
            f.set_x(i.rd, ir.CreateZExt(ir.CreateTrunc(f.extract(f.v(i.rn), 0), ir.getIntNTy(bits)), ir.getInt64Ty()));
        }
        return outcome::translated;
    }
    outcome select() const {
        const u32 quiet = f.facts[i.rn].quiet & f.facts[i.rm].quiet & 1u << log_of(bits);
        f.set_v(i.rd, f.lowest(f.as(ir.CreateSelect(f.condition(i.condition), f.v(i.rn), f.v(i.rm)), ir.getIntNTy(bits))));
        f.facts[i.rd].quiet = quiet;
        return outcome::translated;
    }
};

}  // namespace

bool is_floating(const insn &i) {
    switch (i.family) {
    case family_floats: return true;
    case family_vectors: break;
    default: return false;
    }
    return form_mnemonic(i.form)[0] == 'f' ? i.layout != layout_asimdimm : i.op == op_scvtf || i.op == op_ucvtf;
}

bool by_mode(const insn &i) {
    return is_floating(i) && i.op != op_fmov && i.op != op_fabs && i.op != op_fneg && i.op != op_fcsel;
}

outcome lift_floats(frame &f, const insn &i) {
    using namespace exact;
    floating o(f, i);
    const bool zero = i.layout == layout_asimdmisc || i.layout == layout_asisdmisc || i.layout == layout_asimdmiscfp16 || i.layout == layout_asisdmiscfp16;
    const bool pair = i.layout == layout_asisdpair;
    auto two = [&](exact::operation op) { return pair ? o.pairs(op) : o.two(op); };
    switch (i.op) {
    case op_fmov: return o.move();
    case op_fcsel: return o.select();
    case op_fabs: return o.sign(false);
    case op_fneg: return o.sign(true);
    case op_fsqrt: return o.root();
    case op_fadd: return two(add);
    case op_fsub: return two(sub);
    case op_fmul: return two(mul);
    case op_fdiv: return two(div);
    case op_fmax: return two(max);
    case op_fmin: return two(min);
    case op_fmaxnm: return two(max_number);
    case op_fminnm: return two(min_number);
    case op_fnmul: return two(negated_mul);
    case op_fmulx: return two(mul_extended);
    case op_fabd: return two(difference);
    case op_frecps: return two(reciprocal_step);
    case op_frsqrts: return two(root_step);
    case op_faddp: return o.pairs(add);
    case op_fmaxp: return o.pairs(max);
    case op_fminp: return o.pairs(min);
    case op_fmaxnmp: return o.pairs(max_number);
    case op_fminnmp: return o.pairs(min_number);
    case op_fmaxv: return o.across(max);
    case op_fminv: return o.across(min);
    case op_fmaxnmv: return o.across(max_number);
    case op_fminnmv: return o.across(min_number);
    case op_fmla: return o.fused_sum(i.rd, false, false);
    case op_fmls: return o.fused_sum(i.rd, true, false);
    case op_fmadd: return o.fused_sum(i.ra, false, false);
    case op_fmsub: return o.fused_sum(i.ra, true, false);
    case op_fnmadd: return o.fused_sum(i.ra, true, true);
    case op_fnmsub: return o.fused_sum(i.ra, false, true);
    case op_fmlal: return o.fused_long(false, false);
    case op_fmlal2: return o.fused_long(true, false);
    case op_fmlsl: return o.fused_long(false, true);
    case op_fmlsl2: return o.fused_long(true, true);
    case op_fcadd: return o.complex(true);
    case op_fcmla: return o.complex(false);
    case op_fcmp:
    case op_fcmpe: return o.compare_flags();
    case op_fccmp:
    case op_fccmpe: return o.compare_if();
    case op_fcmeq: return o.compare(equal, zero);
    case op_fcmge: return o.compare(at_least, zero);
    case op_fcmgt: return o.compare(greater, zero);
    case op_fcmle: return o.compare(at_least, true, true);
    case op_fcmlt: return o.compare(greater, true, true);
    case op_facge: return o.compare(absolute_at_least, false);
    case op_facgt: return o.compare(absolute_greater, false);
    case op_frintn: return o.round(nearest_even, false);
    case op_frintp: return o.round(upward, false);
    case op_frintm: return o.round(downward, false);
    case op_frintz: return o.round(to_zero, false);
    case op_frinta: return o.round(nearest_away, false);
    case op_frintx: return o.round(exact::by_mode, true);
    case op_frinti: return o.round(exact::by_mode, false);
    case op_frint32z: return o.round_within(32, false);
    case op_frint32x: return o.round_within(32, true);
    case op_frint64z: return o.round_within(64, false);
    case op_frint64x: return o.round_within(64, true);
    case op_fcvtns: return o.to_integer(false, nearest_even);
    case op_fcvtnu: return o.to_integer(true, nearest_even);
    case op_fcvtps: return o.to_integer(false, upward);
    case op_fcvtpu: return o.to_integer(true, upward);
    case op_fcvtms: return o.to_integer(false, downward);
    case op_fcvtmu: return o.to_integer(true, downward);
    case op_fcvtas: return o.to_integer(false, nearest_away);
    case op_fcvtau: return o.to_integer(true, nearest_away);
    case op_fcvtzs: return o.to_integer(false, to_zero);
    case op_fcvtzu: return o.to_integer(true, to_zero);
    case op_fjcvtzs: return o.javascript();
    case op_scvtf: return o.from_integer(false);
    case op_ucvtf: return o.from_integer(true);
    case op_fcvt: {
        const u32 to = i.word >> 15 & 3;
        return o.convert(to == 0 ? 32 : to == 1 ? 64 : 16, false);
    }
    case op_fcvtl: return o.convert(2 * i.lane, true);
    case op_fcvtn: return o.convert(i.lane, true);
    case op_fcvtxn:                                      // rounds to odd; the double by itself, or two of them
        o.q.op = exact::convert, o.q.lane = 3, o.q.other = 2, o.q.round = to_odd, o.q.upper = i.whole;
        return o.by_routine();
    case op_frecpe: return o.estimate(reciprocal);
    case op_frsqrte: return o.estimate(reciprocal_root);
    case op_frecpx: return o.estimate(reciprocal_exponent);
    default: return outcome::not_translated;
    }
}

}  // namespace p18::arm64
