// The family `vectors` of forms.tsv but for its floating point (floats.cpp): integers in lanes, moves of lanes and registers,
// constants, tables, and the products of polynomials. "ISA" is the Power ISA 2.07B, "ARM" the manual DDI 0487 N.a.a.
//
// Where LLVM has an operation of its own for the lanes, it is used. The POWER8 instructions called by name count lanes from the left
// of the register, arm64 from the right of each half: byte b of arm64 is byte b ^ 7, halfword n is n ^ 3, word n is n ^ 1. So their
// "even" lanes are arm64's odd ones, on hosts of either byte order.
//
// FPSR's QC is SAT of the host's VSCR (exact.h). The instructions of POWER8 that set it are written as assembly, so that none is
// dropped or made by LLVM where nothing saturates, and get no lanes the instruction does not look at.
#include <llvm/IR/IntrinsicsPowerPC.h>

#include <algorithm>

#include "frame.h"

namespace p18::arm64 {
namespace {

using llvm::Value;
using I = llvm::Instruction;
using P = llvm::CmpInst;
namespace on = llvm::Intrinsic;

struct simd {
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    const u32 bits, count;                               // of a lane; lanes in 128 bits

    simd(frame &f, const insn &i) : f(f), i(i), ir(f.ir), bits(i.lane), count(128 / i.lane) {}

    outcome set(Value *v) const {                        // what the instruction leaves out is cleared
        f.set_v(i.rd, f.given(i, v));
        return outcome::translated;
    }
    outcome set_all(Value *v) const {
        f.set_v(i.rd, v);
        return outcome::translated;
    }
    Value *n(u32 b = 0) const { return f.lanes(i.rn, b ? b : bits); }
    Value *d(u32 b = 0) const { return f.lanes(i.rd, b ? b : bits); }
    Value *m(u32 b = 0) const {
        Value *v = f.lanes(i.rm, b ? b : bits);
        return i.element != no_element && (i.layout == layout_asimdelem || i.layout == layout_asisdelem) ? f.repeated(v, i.element) : v;
    }
    Value *taken(Value *v) const { return f.taken(i, v, bits); }
    Value *every(u64 v) const { return f.every(bits, v); }
    Value *with_sign(Value *mask, Value *like) const { return ir.CreateSExt(mask, like->getType()); }
    Value *host(on::ID op, llvm::ArrayRef<Value *> v) const { return ir.CreateIntrinsic(op, v); }

    // An instruction of the host that may set SAT.
    Value *saturating(const std::string &name, llvm::ArrayRef<Value *> v, u32 result) const {
        std::string text = name + " $0", constraints = "=v";
        std::vector<llvm::Type *> types;
        for (size_t k = 0; k < v.size(); k++) {
            text += ",$" + std::to_string(k + 1);
            constraints += ",v";
            types.push_back(v[k]->getType());
        }
        llvm::FunctionType *t = llvm::FunctionType::get(f.nothing(result)->getType(), types, false);
        llvm::CallInst *c = ir.CreateCall(t, llvm::InlineAsm::get(t, text, constraints, true), v);
        c->setDoesNotThrow();
        return c;
    }
    static std::string letter(u32 b) { return b == 8 ? "b" : b == 16 ? "h" : b == 32 ? "w" : "d"; }

    // a + b or a - b, kept within the lane's numbers. Lanes of 64 bits by themselves, as POWER8 has none that saturate.
    Value *limited(bool add, bool is_signed, Value *a, Value *b) const {
        const u32 w = a->getType()->getScalarSizeInBits();
        if (w < 64)
            return saturating(std::string(add ? "vadd" : "vsub") + (is_signed ? "s" : "u") + letter(w) + "s", {a, b}, w);
        Value *r = add ? ir.CreateAdd(a, b) : ir.CreateSub(a, b), *over;
        if (is_signed) {
            Value *x = ir.CreateXor(a, r), *y = add ? ir.CreateXor(b, r) : ir.CreateXor(a, b);
            over = ir.CreateAShr(ir.CreateAnd(x, y), 63);
            r = selected(over, ir.CreateXor(ir.CreateAShr(a, 63), f.every(64, ~u64{0} >> 1)), r);
        } else {
            over = with_sign(add ? ir.CreateICmpULT(r, a) : ir.CreateICmpULT(a, b), r);
            r = add ? ir.CreateOr(r, over) : ir.CreateAnd(r, ir.CreateNot(over));
        }
        f.raise_saturation(over);
        return r;
    }
    Value *selected(Value *mask, Value *a, Value *b) const { return ir.CreateOr(ir.CreateAnd(mask, a), ir.CreateAnd(ir.CreateNot(mask), b)); }

    // operations of lanes

    outcome each(I::BinaryOps op) const { return set(ir.CreateBinOp(op, n(), m())); }
    outcome each(on::ID op) const { return set(ir.CreateBinaryIntrinsic(op, n(), m())); }
    outcome compared(P::Predicate p, bool with_zero = false) const {
        Value *a = n();
        return set(with_sign(ir.CreateICmp(p, a, with_zero ? every(0) : m()), a));
    }
    outcome multiplied(int with) const {                 // 0: mul, 1: mla, -1: mls
        Value *p = ir.CreateMul(n(), m());
        return set(!with ? p : with > 0 ? ir.CreateAdd(d(), p) : ir.CreateSub(d(), p));
    }
    // (a + b + 1) >> 1 with a bit more than the lane has: vavg*. The other three come from it: a - b is a + ~b + 1.
    Value *average(bool is_signed, Value *a, Value *b) const {
        static const on::ID of[][3] = {{on::ppc_altivec_vavgub, on::ppc_altivec_vavguh, on::ppc_altivec_vavguw}, {on::ppc_altivec_vavgsb, on::ppc_altivec_vavgsh, on::ppc_altivec_vavgsw}};
        const u32 w = a->getType()->getScalarSizeInBits();
        return host(of[is_signed][w / 16], {a, b});
    }
    outcome halved(bool is_signed) const {               // shadd, uhadd: without the 1, so the carry of both lowest bits alone
        Value *a = n(), *b = m(), *half = ir.CreateXor(a, b);
        return set(ir.CreateAdd(ir.CreateAnd(a, b), is_signed ? ir.CreateAShr(half, 1) : ir.CreateLShr(half, 1)));
    }
    outcome halved_difference(bool is_signed) const {
        Value *v = average(is_signed, n(), ir.CreateNot(m()));
        return set(is_signed ? v : ir.CreateXor(v, every(u64{1} << (bits - 1))));
    }
    Value *difference(bool is_signed, Value *a, Value *b) const {
        // as assembly, since LLVM would make it of two subtractions that saturate, and set QC
        const std::string name = "vsubu" + letter(a->getType()->getScalarSizeInBits()) + "m $0,$1,$2";
        llvm::FunctionType *t = llvm::FunctionType::get(a->getType(), {a->getType(), a->getType()}, false);
        llvm::CallInst *c = ir.CreateCall(t, llvm::InlineAsm::get(t, name, "=v,v,v", false),
                                          {ir.CreateBinaryIntrinsic(is_signed ? on::smax : on::umax, a, b), ir.CreateBinaryIntrinsic(is_signed ? on::smin : on::umin, a, b)});
        c->setDoesNotThrow();
        return c;
    }

    // Shifts by lanes: the lowest byte of m's lane, with its sign; below 0 to the right. POWER8 takes the count modulo the lane's
    // size, so a count that is too large is told by a compare of its own.
    Value *shifted(bool is_signed, Value *v, Value *by) const {
        Value *low = every(bits - 1), *limit = every(bits), *back = ir.CreateNeg(by);
        Value *left = ir.CreateShl(v, ir.CreateAnd(by, low));
        left = ir.CreateAnd(left, with_sign(ir.CreateICmpULT(by, limit), v));
        Value *right;
        if (is_signed) {
            right = ir.CreateAShr(v, ir.CreateBinaryIntrinsic(on::umin, back, low));      // too far to the right: the sign, as by one bit less
            return selected(ir.CreateAShr(by, bits - 1), right, left);
        }
        right = ir.CreateAnd(ir.CreateLShr(v, ir.CreateAnd(back, low)), with_sign(ir.CreateICmpULT(back, limit), v));
        return ir.CreateOr(left, right);                 // the same where the count is 0
    }
    Value *count_of() const {                            // m's lowest bytes as numbers of a lane
        Value *by = m();
        return bits == 8 ? by : ir.CreateAShr(ir.CreateShl(by, bits - 8), bits - 8);
    }
    Value *half_up(Value *v, bool is_signed) const {     // (v + 1) >> 1
        if (bits < 64)
            return average(is_signed, v, every(0));
        return ir.CreateAdd(is_signed ? ir.CreateAShr(v, 1) : ir.CreateLShr(v, 1), ir.CreateAnd(v, every(1)));
    }
    outcome shift_by_lanes(bool is_signed, bool rounds) const {
        Value *by = count_of();
        if (!rounds)
            return set(shifted(is_signed, n(), by));
        Value *right = ir.CreateAShr(by, bits - 1);      // one less to the right, and then the last one with rounding
        Value *v = shifted(is_signed, n(), ir.CreateSub(by, right));
        return set(selected(right, half_up(v, is_signed), v));
    }
    Value *to_right(Value *v, bool is_signed, bool rounds, u32 by) const {           // by 1 to the lane's size
        if (rounds) {
            Value *less = by == 1 ? v : is_signed ? ir.CreateAShr(v, by - 1) : ir.CreateLShr(v, by - 1);
            const u32 w = v->getType()->getScalarSizeInBits();
            if (w < 64)
                return average(is_signed, less, f.every(w, 0));
            return ir.CreateAdd(is_signed ? ir.CreateAShr(less, 1) : ir.CreateLShr(less, 1), ir.CreateAnd(less, f.every(64, 1)));
        }
        const u32 w = v->getType()->getScalarSizeInBits();
        if (by >= w && !is_signed)
            return f.nothing(w);
        return is_signed ? ir.CreateAShr(v, std::min(by, w - 1)) : ir.CreateLShr(v, by);
    }
    outcome right(bool is_signed, bool rounds, bool adds) const {
        Value *v = to_right(n(), is_signed, rounds, i.amount);
        return set(adds ? ir.CreateAdd(d(), v) : v);
    }
    outcome inserted(bool left) const {                  // sli, sri: the other bits of rd stay
        const u64 all = bits == 64 ? ~u64{0} : (u64{1} << bits) - 1;
        if (!left && i.amount == bits)
            return set(d());
        Value *v = left ? ir.CreateShl(n(), i.amount) : ir.CreateLShr(n(), i.amount), *mask = every(left ? all << i.amount : all >> i.amount);
        return set(selected(mask, v, d()));
    }
    outcome left_limited(bool from_signed, bool to_signed) const {        // sqshl, uqshl, sqshlu by a constant
        Value *a = taken(n()), *r = ir.CreateShl(a, i.amount);
        if (!i.amount && from_signed == to_signed)
            return set(a);
        Value *back = to_signed ? ir.CreateAShr(r, i.amount) : ir.CreateLShr(r, i.amount), *over = with_sign(ir.CreateICmpNE(back, a), r);
        Value *most = to_signed ? ir.CreateXor(ir.CreateAShr(a, bits - 1), every(~u64{0} >> (65 - bits))) : every(~u64{0});
        if (from_signed && !to_signed) {                 // a number below 0 becomes 0
            Value *below = ir.CreateAShr(a, bits - 1);
            over = ir.CreateOr(over, below);
            most = ir.CreateNot(below);
        }
        f.raise_saturation(over);
        return set(selected(over, most, r));
    }

    // long and narrow lanes

    // Those lanes of a register that an instruction makes wide: of the lower half, or of the upper one ("2")
    Value *wide(Value *v, bool is_signed, u32 left = 0) const {
        const u32 off = i.whole ? count / 2 : 0;
        std::vector<int> mask(count);
        const bool high = is_signed || left;             // into the upper part of the wide lane, then down
        for (u32 k = 0; k < count; k++)
            mask[k] = (k & 1) == (high ? 1u : 0u) ? int(off + k / 2) : int(count);
        Value *w = f.as(f.shuffle(v, f.nothing(bits), mask), ir.getIntNTy(2 * bits));
        return !high ? w : is_signed ? ir.CreateAShr(w, bits - left) : ir.CreateLShr(w, bits - left);
    }
    Value *long_product(Value *a, Value *b, bool is_signed) const {       // of the same lanes
        static const on::ID of[][3][2] = {{{on::ppc_altivec_vmuleub, on::ppc_altivec_vmuloub}, {on::ppc_altivec_vmuleuh, on::ppc_altivec_vmulouh}, {on::ppc_altivec_vmuleuw, on::ppc_altivec_vmulouw}},
                                          {{on::ppc_altivec_vmulesb, on::ppc_altivec_vmulosb}, {on::ppc_altivec_vmulesh, on::ppc_altivec_vmulosh}, {on::ppc_altivec_vmulesw, on::ppc_altivec_vmulosw}}};
        Value *odd = host(of[is_signed][bits / 16][0], {a, b}), *even = host(of[is_signed][bits / 16][1], {a, b});
        const u32 n = count / 2, off = i.whole ? n : 0;
        std::vector<int> mask;
        for (u32 k = off; k < off + n; k++)
            mask.push_back(int(k / 2 + (k & 1 ? n : 0)));
        return f.shuffle(even, odd, mask);
    }
    outcome set_wide(Value *v, int with = 0) const {     // 1: added to rd, -1: taken from it
        Value *a = with ? d(2 * bits) : nullptr;
        return set_all(!with ? v : with > 0 ? ir.CreateAdd(a, v) : ir.CreateSub(a, v));
    }
    outcome long_sum(bool is_signed, bool adds, bool first_wide) const {
        Value *a = first_wide ? n(2 * bits) : wide(n(), is_signed), *b = wide(m(), is_signed);
        return set_all(adds ? ir.CreateAdd(a, b) : ir.CreateSub(a, b));
    }
    outcome long_difference(bool is_signed, bool adds) const { return set_wide(wide(difference(is_signed, n(), m()), false), adds); }
    outcome doubled_product(int with) const {            // sqdmull, sqdmlal, sqdmlsl: both steps saturate
        Value *p = long_product(taken(n()), taken(m()), true);
        if (i.scalar)
            p = f.repeated(p, 0);
        p = limited(true, true, p, p);
        if (with) {
            Value *a = d(2 * bits);
            p = limited(with > 0, true, i.scalar ? f.repeated(a, 0) : a, p);
        }
        return set_all(i.scalar ? f.lowest(p) : p);
    }
    outcome doubled_high(bool rounds) const {            // sqdmulh, sqrdmulh: only the square of the least number saturates
        Value *a = taken(n()), *b = taken(m());
        if (bits == 16)
            return set(saturating(rounds ? "vmhraddshs" : "vmhaddshs", {a, b, f.nothing(16)}, 16));
        Value *odd = host(on::ppc_altivec_vmulesw, {a, b}), *even = host(on::ppc_altivec_vmulosw, {a, b});
        auto twice = [&](Value *v) {
            v = ir.CreateShl(v, 1);
            return f.as(rounds ? ir.CreateAdd(v, f.every(64, u64{1} << 31)) : v, ir.getInt32Ty());
        };
        Value *r = f.shuffle(twice(even), twice(odd), {1, 5, 3, 7}), *over = with_sign(ir.CreateICmpEQ(r, every(0x80000000)), r);
        f.raise_saturation(over);
        return set(ir.CreateXor(r, over));
    }
    outcome doubled_high_sum(bool subtracts) const {     // sqrdmlah, sqrdmlsh
        if (bits == 16 && !subtracts)
            return set(saturating("vmhraddshs", {taken(n()), taken(m()), taken(d())}, 16));
        return by_routine(subtracts ? exact::doubled_high_subtract : exact::doubled_high_add, false);
    }
    outcome by_routine(exact::operation op, bool is_unsigned) const {
        exact::request r{op, u32(__builtin_ctz(bits)) - 3};
        r.rd = i.rd, r.rn = i.rn, r.rm = i.rm == zero ? 0 : i.rm;
        r.whole = i.whole, r.scalar = i.scalar, r.is_unsigned = is_unsigned;
        r.with_zero = i.rm == zero;
        if (i.element != no_element && (i.layout == layout_asimdelem || i.layout == layout_asisdelem))
            r.by_element = true, r.element = i.element;
        f.exact_vector(r);
        return outcome::translated;
    }

    // Narrow lanes made of wide ones: into the lower half, or into the upper one while the lower stays ("2"); a scalar's into lane 0
    outcome set_narrow(Value *v, bool high = false) const {        // v: the wide register as narrow lanes; `high`: of each the upper part
        std::vector<int> mask(count);
        const u32 off = i.whole ? count / 2 : 0;
        for (u32 k = 0; k < count; k++)
            mask[k] = k - off < count / 2 ? int(2 * (k - off) + high) : i.whole ? int(count + k) : int(count);
        return set_all(f.shuffle(v, i.whole ? d() : f.nothing(bits), mask));
    }
    // The host packs two registers with saturation, from the left, so that the two words of each half have changed places.
    outcome set_limited(Value *v, bool from_signed, bool to_signed) const {
        if (i.scalar)
            v = f.repeated(v, 0);
        const std::string name = std::string("vpk") + (from_signed ? "s" : "u") + letter(2 * bits) + (to_signed ? "s" : "u") + "s";
        Value *r = f.as(saturating(name, {v, v}, bits), ir.getInt32Ty());
        r = f.shuffle(r, r, {1, 0, 3, 2});
        if (i.scalar)
            return set(f.as(r, ir.getIntNTy(bits)));
        return set_all(i.whole ? f.shuffle(f.v(i.rd), f.as_xmm(r), {0, 2}) : f.lower(r));
    }
    outcome narrowed_shift(bool rounds) const {          // shrn, rshrn
        Value *v = n(2 * bits);
        if (!rounds && i.amount == bits)
            return set_narrow(n(), true);
        if (rounds)
            v = ir.CreateAdd(v, f.every(2 * bits, u64{1} << (i.amount - 1)));
        return set_narrow(f.as(ir.CreateLShr(v, i.amount), ir.getIntNTy(bits)));
    }
    outcome limited_shift(bool rounds, bool from_signed, bool to_signed) const {
        return set_limited(to_right(n(2 * bits), from_signed, rounds, i.amount), from_signed, to_signed);
    }
    outcome high_sum(bool adds, bool rounds) const {     // addhn, subhn and the rounding ones
        Value *a = n(2 * bits), *b = m(2 * bits), *v = adds ? ir.CreateAdd(a, b) : ir.CreateSub(a, b);
        if (rounds)
            v = ir.CreateAdd(v, f.every(2 * bits, u64{1} << (bits - 1)));
        return set_narrow(f.as(v, ir.getIntNTy(bits)), true);
    }
    Value *pair_sums(Value *v, bool is_signed) const {   // of neighbours, in wide lanes
        Value *w = f.as(v, ir.getIntNTy(2 * bits));
        if (is_signed)
            return ir.CreateAdd(ir.CreateAShr(ir.CreateShl(w, bits), bits), ir.CreateAShr(w, bits));
        return ir.CreateAdd(ir.CreateAnd(w, f.every(2 * bits, ~u64{0} >> (64 - bits))), ir.CreateLShr(w, bits));
    }
    outcome sums_of_four(bool is_signed) const {         // sdot, udot
        Value *a = n(), *b = i.element == no_element ? m() : f.as(f.repeated(f.lanes(i.rm, 32), i.element), ir.getInt8Ty()), *c = d(32);
        if (!is_signed)
            return set(host(on::ppc_altivec_vmsumubm, {a, b, c}));
        // vmsummbm takes the second number without a sign: b + 128 there, and 128 a taken away again
        Value *top = f.every(8, 0x80), *more = host(on::ppc_altivec_vmsummbm, {a, ir.CreateXor(b, top), c});
        return set(ir.CreateSub(more, host(on::ppc_altivec_vmsummbm, {a, top, f.nothing(32)})));
    }

    // across a register

    template <typename F> outcome pairs(F make) const {  // of n, then of m
        const u32 used = i.whole ? count : count / 2;
        std::vector<int> even(count, -1), odd(count, -1);
        for (u32 k = 0; k < used; k++) {
            const u32 from = 2 * k < used ? 2 * k : count + 2 * k - used;
            even[k] = int(from), odd[k] = int(from + 1);
        }
        Value *a = n(), *b = m();
        return set(make(f.shuffle(a, b, even), f.shuffle(a, b, odd)));
    }
    template <typename F> outcome across(F make) const {
        // the register turned by half of what is left, which POWER8 does without a constant; bytes counted from the left, b ^ 7
        Value *v = i.whole ? n() : f.as(f.repeated(f.v(i.rn), 0), ir.getIntNTy(bits));
        for (u32 by = i.whole ? 8 : 4; by >= bits / 8; by /= 2) {
            std::vector<int> mask(16);
            for (u32 k = 0; k < 16; k++)
                mask[k] = int(((k ^ 7) + by) % 16 ^ 7);
            Value *b = f.as(v, ir.getInt8Ty());
            v = make(v, f.as(f.shuffle(b, b, mask), ir.getIntNTy(bits)));
        }
        return set_all(f.lowest(v));
    }
    // vsumsws adds up four words, into the last one from the left: lane 2
    Value *sum_of_words(Value *v) const { return f.repeated(f.as(host(on::ppc_altivec_vsumsws, {v, f.nothing(32)}), ir.getInt32Ty()), 2); }
    outcome sum(bool is_long, bool is_signed) const {    // addv, saddlv, uaddlv
        const u32 to = is_long ? 2 * bits : bits;
        if (bits == 32) {
            if (!is_long)
                return across([&](Value *a, Value *b) { return ir.CreateAdd(a, b); });
            Value *v = pair_sums(n(), is_signed);
            return set_all(f.lowest(ir.CreateAdd(v, f.shuffle(v, v, {1, 0}))));
        }
        Value *v = f.as(i.whole ? n() : f.lower(n()), ir.getIntNTy(bits));
        if (bits == 16 && !is_signed && is_long)
            v = pair_sums(v, false);
        else
            v = host(bits == 16 ? on::ppc_altivec_vsum4shs : is_signed && is_long ? on::ppc_altivec_vsum4sbs : on::ppc_altivec_vsum4ubs, {v, f.nothing(32)});
        return set_all(f.lowest(f.as(sum_of_words(v), ir.getIntNTy(to))));
    }

    // lanes and registers moved

    outcome arranged(bool second, u32 how) const {       // 0: uzp, 1: trn, 2: zip
        const u32 used = i.whole ? count : count / 2;
        std::vector<int> mask(count, int(2 * count - 1));
        for (u32 k = 0; k < used; k++) {
            const u32 from = how == 0 ? 2 * k + second : how == 1 ? (k & ~1u) + second : k / 2 + (second ? used / 2 : 0);
            const bool other = how == 0 ? from >= used : k & 1;
            mask[k] = int(how == 0 && other ? count + from - used : other ? count + from : from);
        }
        return set(f.shuffle(n(), m(), mask));
    }
    outcome extracted() const {                          // ext: bytes from `amount` on, of n and then m
        const u32 used = i.whole ? 16 : 8;
        std::vector<int> mask(16, 0);
        for (u32 k = 0; k < used; k++)
            mask[k] = int(k + i.amount < used ? k + i.amount : 16 + k + i.amount - used);
        return set(f.shuffle(n(), m(), mask));
    }
    outcome turned(u32 within) const {                   // rev16, rev32, rev64: lanes of each part of so many bits in the other order
        std::vector<int> mask(count);
        for (u32 k = 0; k < count; k++)
            mask[k] = int(k ^ (within / bits - 1));
        return set(f.shuffle(n(), n(), mask));
    }
    // tbl and tbx. vperm takes the lowest five bits of a byte as its number among 32, counted from the left: arm64's b ^ 7.
    outcome from_table(bool keeps) const {
        auto table = [&](u32 k) { return f.lanes((i.rn + k) % 32, 32); };
        auto looked_up = [&](Value *a, Value *b, Value *at) { return f.as(host(on::ppc_altivec_vperm, {a, b, at}), ir.getInt8Ty()); };
        Value *index = m(8), *seven = f.every(8, 7), *r;
        if (i.count == 1 && !keeps) {                    // a number above 15 finds a zero in the second register
            Value *at = ir.CreateXor(ir.CreateBinaryIntrinsic(on::umin, index, f.every(8, 31)), seven);
            return set(looked_up(table(0), f.nothing(32), at));
        }
        Value *at = ir.CreateXor(index, seven);
        r = looked_up(table(0), i.count > 1 ? table(1) : f.nothing(32), at);
        if (i.count > 2) {
            Value *more = looked_up(table(2), i.count > 3 ? table(3) : f.nothing(32), at);
            r = selected(with_sign(ir.CreateICmpUGT(index, f.every(8, 31)), r), more, r);
        }
        Value *inside = with_sign(ir.CreateICmpULT(index, f.every(8, 16 * i.count)), r);
        return set(keeps ? selected(inside, r, d(8)) : ir.CreateAnd(r, inside));
    }
    outcome lane_moves() const {
        llvm::Type *lane = ir.getIntNTy(bits);
        switch (i.op) {
        case op_umov:
        case op_smov: {
            Value *v = f.extract(n(), i.element);
            f.set_x(i.rd, i.op == op_umov ? ir.CreateZExt(v, ir.getIntNTy(i.size)) : ir.CreateSExt(v, ir.getIntNTy(i.size)));
            return outcome::translated;
        }
        case op_ins: {
            Value *v = i.word >> 29 & 1 ? f.extract(n(), i.element_2) : ir.CreateTrunc(f.x(i.rn), lane);
            return set_all(f.insert(d(), v, i.element));
        }
        default:                                         // dup
            if (i.scalar)
                return set_all(f.insert(every(0), f.extract(n(), i.element), 0));
            if (i.element != no_element)
                return set(f.repeated(n(), i.element));
            return set(f.repeated(f.insert(every(0), ir.CreateTrunc(f.x(i.rn), lane), 0), 0));
        }
    }
    outcome constant() const {
        Value *v = f.every(64, u64(i.value));
        switch (i.op) {
        case op_mvni: v = ir.CreateNot(v); break;
        case op_orr: v = ir.CreateOr(f.v(i.rd), v); break;
        case op_bic: v = ir.CreateAnd(f.v(i.rd), ir.CreateNot(v)); break;
        default: break;
        }
        set(v);
        if (i.op == op_fmov || (i.op == op_movi && !i.value))
            f.facts[i.rd].quiet = ~0u;
        return outcome::translated;
    }

    // the bits of a register

    outcome chosen(u32 how) const {                      // 0: bsl, 1: bit, 2: bif
        Value *a = f.v(i.rn), *b = f.v(i.rm), *c = f.v(i.rd);
        return set(how == 0 ? selected(c, a, b) : how == 1 ? selected(b, a, c) : selected(b, c, a));
    }
    outcome logic() const {
        Value *a = f.v(i.rn), *b = f.v(i.rm);
        switch (i.op) {
        case op_and: return set(ir.CreateAnd(a, b));
        case op_bic: return set(ir.CreateAnd(a, ir.CreateNot(b)));
        case op_orn: return set(ir.CreateOr(a, ir.CreateNot(b)));
        case op_eor: return set(ir.CreateXor(a, b));
        default:
            if (i.rn != i.rm)
                return set(ir.CreateOr(a, b));
            const frame::fact known = f.facts[i.rn];     // a move
            set(a);
            f.facts[i.rd] = known;
            return outcome::translated;
        }
    }
    outcome turned_bits() const {                        // rbit: of each half byte by a table
        std::vector<llvm::Constant *> of_low, of_high;
        for (u32 k = 0; k < 16; k++) {
            const u32 t = (k & 1) << 3 | (k & 2) << 1 | (k & 4) >> 1 | (k & 8) >> 3;
            of_low.push_back(ir.getInt8(u8(t << 4)));
            of_high.push_back(ir.getInt8(u8(t)));
        }
        // the tables lie as vperm counts, from the left, on hosts of either byte order
        auto table = [&](std::vector<llvm::Constant *> &t) {
            if (f.opt.little)
                std::reverse(t.begin(), t.end());
            return ir.CreateBitCast(llvm::ConstantVector::get(t), f.nothing(32)->getType());
        };
        Value *a = table(of_low), *b = table(of_high), *v = n(8);
        auto look = [&](Value *t, Value *at) { return host(on::ppc_altivec_vperm, {t, t, at}); };
        return set(ir.CreateOr(look(a, v), look(b, ir.CreateLShr(v, 4))));           // vperm looks at bit 4 too: the table lies there twice
    }

    // products of polynomials over {0, 1}: vpmsumb and vpmsumd add up the products of the two lanes of each wide lane

    outcome polynomials() const {                        // pmul: the lower byte of each
        Value *a = n(), *b = m();
        auto half = [&](u64 mask) { return f.as(host(on::ppc_altivec_crypto_vpmsumb, {ir.CreateAnd(a, f.as(f.every(16, mask), ir.getInt8Ty())), b}), ir.getInt8Ty()); };
        std::vector<int> mask;
        for (int k = 0; k < 16; k++)
            mask.push_back((k & ~1) + (k & 1 ? 16 : 0));
        return set(f.shuffle(half(0xFF), half(0xFF00), mask));
    }
    outcome long_polynomials() const {                   // pmull
        if (bits == 8)
            return set_all(host(on::ppc_altivec_crypto_vpmsumb, {f.as(wide(n(), false), ir.getInt8Ty()), f.as(wide(m(), false), ir.getInt8Ty())}));
        Value *a = i.whole ? f.shuffle(f.nothing(64), n(), {0, 3}) : f.shuffle(n(), f.nothing(64), {0, 2});
        Value *p = host(on::ppc_altivec_crypto_vpmsumd, {a, m()});
        return set_all(f.shuffle(p, p, {1, 0}));
    }

    outcome one_register() const {
        Value *a = n();
        switch (i.op) {
        case op_rev16: return turned(16);
        case op_rev32: return turned(32);
        case op_rev64: return turned(64);
        case op_not: return set(ir.CreateNot(a));
        case op_rbit: return turned_bits();
        case op_cnt: return set(ir.CreateUnaryIntrinsic(on::ctpop, a));
        case op_clz: return set(ir.CreateBinaryIntrinsic(on::ctlz, a, ir.getFalse()));
        case op_cls: {
            Value *unlike = ir.CreateXor(a, ir.CreateAShr(a, bits - 1));
            return set(ir.CreateSub(ir.CreateBinaryIntrinsic(on::ctlz, unlike, ir.getFalse()), every(1)));
        }
        case op_neg: return set(ir.CreateNeg(a));
        case op_abs: return set(ir.CreateBinaryIntrinsic(on::smax, a, ir.CreateNeg(a)));
        case op_sqneg: return set(limited(false, true, every(0), taken(a)));
        case op_sqabs: {
            Value *v = taken(a);
            return set(ir.CreateBinaryIntrinsic(on::smax, v, limited(false, true, every(0), v)));
        }
        // a signed number and one without a sign: with its top bit turned the one is of the other kind
        case op_suqadd: return set(ir.CreateXor(limited(true, false, ir.CreateXor(taken(d()), every(u64{1} << (bits - 1))), taken(a)), every(u64{1} << (bits - 1))));
        case op_usqadd: return set(ir.CreateXor(limited(true, true, ir.CreateXor(taken(d()), every(u64{1} << (bits - 1))), taken(a)), every(u64{1} << (bits - 1))));
        case op_cmgt: return compared(P::ICMP_SGT, true);
        case op_cmge: return compared(P::ICMP_SGE, true);
        case op_cmeq: return compared(P::ICMP_EQ, true);
        case op_cmle: return compared(P::ICMP_SLE, true);
        case op_cmlt: return compared(P::ICMP_SLT, true);
        case op_saddlp: return set(pair_sums(a, true));
        case op_uaddlp: return set(pair_sums(a, false));
        case op_sadalp: return set(ir.CreateAdd(d(2 * bits), pair_sums(a, true)));
        case op_uadalp: return set(ir.CreateAdd(d(2 * bits), pair_sums(a, false)));
        case op_xtn: return set_narrow(a);
        case op_sqxtn: return set_limited(n(2 * bits), true, true);
        case op_sqxtun: return set_limited(n(2 * bits), true, false);
        case op_uqxtn: return set_limited(n(2 * bits), false, false);
        case op_shll: return set_all(wide(a, false, bits));
        case op_urecpe: return by_routine(exact::reciprocal_integer, true);
        case op_ursqrte: return by_routine(exact::reciprocal_root_integer, true);
        default: return outcome::not_translated;
        }
    }

    outcome three_registers() const {
        const bool u = i.word >> 29 & 1;
        switch (i.op) {
        case op_and: case op_bic: case op_orr: case op_orn: case op_eor: return logic();
        case op_bsl: return chosen(0);
        case op_bit: return chosen(1);
        case op_bif: return chosen(2);
        case op_add: return each(I::Add);
        case op_sub: return each(I::Sub);
        case op_mul: return multiplied(0);
        case op_mla: return multiplied(1);
        case op_mls: return multiplied(-1);
        case op_smax: return each(on::smax);
        case op_smin: return each(on::smin);
        case op_umax: return each(on::umax);
        case op_umin: return each(on::umin);
        case op_cmgt: return compared(P::ICMP_SGT);
        case op_cmge: return compared(P::ICMP_SGE);
        case op_cmhi: return compared(P::ICMP_UGT);
        case op_cmhs: return compared(P::ICMP_UGE);
        case op_cmeq: return compared(P::ICMP_EQ);
        case op_cmtst: return set(with_sign(ir.CreateICmpNE(ir.CreateAnd(n(), m()), every(0)), n()));
        case op_shadd: case op_uhadd: return halved(!u);
        case op_srhadd: case op_urhadd: return set(average(!u, n(), m()));
        case op_shsub: case op_uhsub: return halved_difference(!u);
        case op_sabd: case op_uabd: return set(difference(!u, n(), m()));
        case op_saba: case op_uaba: return set(ir.CreateAdd(d(), difference(!u, n(), m())));
        case op_sqadd: case op_uqadd: return set(limited(true, !u, taken(n()), taken(m())));
        case op_sqsub: case op_uqsub: return set(limited(false, !u, taken(n()), taken(m())));
        case op_sshl: case op_ushl: return shift_by_lanes(!u, false);
        case op_srshl: case op_urshl: return shift_by_lanes(!u, true);
        case op_sqshl: case op_uqshl: return by_routine(exact::shift_left, u);
        case op_sqrshl: case op_uqrshl: return by_routine(exact::shift_left_rounded, u);
        case op_sqdmulh: return doubled_high(false);
        case op_sqrdmulh: return doubled_high(true);
        case op_sqrdmlah: return doubled_high_sum(false);
        case op_sqrdmlsh: return doubled_high_sum(true);
        case op_sdot: case op_udot: return sums_of_four(!u);
        case op_pmul: return polynomials();
        case op_addp: return pairs([&](Value *a, Value *b) { return ir.CreateAdd(a, b); });
        case op_smaxp: return pairs([&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(on::smax, a, b); });
        case op_sminp: return pairs([&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(on::smin, a, b); });
        case op_umaxp: return pairs([&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(on::umax, a, b); });
        case op_uminp: return pairs([&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(on::umin, a, b); });

        case op_saddl: case op_uaddl: return long_sum(!u, true, false);
        case op_saddw: case op_uaddw: return long_sum(!u, true, true);
        case op_ssubl: case op_usubl: return long_sum(!u, false, false);
        case op_ssubw: case op_usubw: return long_sum(!u, false, true);
        case op_sabdl: case op_uabdl: return long_difference(!u, false);
        case op_sabal: case op_uabal: return long_difference(!u, true);
        case op_smull: case op_umull: return set_wide(long_product(n(), m(), !u));
        case op_smlal: case op_umlal: return set_wide(long_product(n(), m(), !u), 1);
        case op_smlsl: case op_umlsl: return set_wide(long_product(n(), m(), !u), -1);
        case op_sqdmull: return doubled_product(0);
        case op_sqdmlal: return doubled_product(1);
        case op_sqdmlsl: return doubled_product(-1);
        case op_pmull: return long_polynomials();
        case op_addhn: return high_sum(true, false);
        case op_subhn: return high_sum(false, false);
        case op_raddhn: return high_sum(true, true);
        case op_rsubhn: return high_sum(false, true);
        default: return outcome::not_translated;
        }
    }

    outcome by_constant() const {
        const bool u = i.word >> 29 & 1;
        switch (i.op) {
        case op_sshr: case op_ushr: return right(!u, false, false);
        case op_ssra: case op_usra: return right(!u, false, true);
        case op_srshr: case op_urshr: return right(!u, true, false);
        case op_srsra: case op_ursra: return right(!u, true, true);
        case op_shl: return set(ir.CreateShl(n(), i.amount));
        case op_sli: return inserted(true);
        case op_sri: return inserted(false);
        case op_sqshl: return left_limited(true, true);
        case op_uqshl: return left_limited(false, false);
        case op_sqshlu: return left_limited(true, false);
        case op_sshll: case op_ushll: return set_all(wide(n(), !u, i.amount));
        case op_shrn: return narrowed_shift(false);
        case op_rshrn: return narrowed_shift(true);
        case op_sqshrn: return limited_shift(false, true, true);
        case op_sqrshrn: return limited_shift(true, true, true);
        case op_sqshrun: return limited_shift(false, true, false);
        case op_sqrshrun: return limited_shift(true, true, false);
        case op_uqshrn: return limited_shift(false, false, false);
        case op_uqrshrn: return limited_shift(true, false, false);
        default: return outcome::not_translated;
        }
    }
};

}  // namespace

outcome lift_vectors(frame &f, const insn &i) {
    if (is_floating(i))
        return lift_floats(f, i);
    const simd s(f, i);
    switch (i.layout) {
    case layout_asimdins:
    case layout_asisdone: return s.lane_moves();
    case layout_asimdimm: return s.constant();
    case layout_asimdperm:
        return s.arranged(i.op == op_uzp2 || i.op == op_trn2 || i.op == op_zip2, i.op == op_uzp1 || i.op == op_uzp2 ? 0 : i.op == op_trn1 || i.op == op_trn2 ? 1 : 2);
    case layout_asimdext: return s.extracted();
    case layout_asimdtbl: return s.from_table(i.op == op_tbx);
    case layout_asisdshf:
    case layout_asimdshf: return s.by_constant();
    case layout_asisdmisc:
    case layout_asimdmisc: return s.one_register();
    case layout_asisdpair: {                             // addp d0, v1.2d
        llvm::Value *v = s.n();
        return s.set(f.ir.CreateAdd(v, f.shuffle(v, v, {1, 0})));
    }
    case layout_asimdall:
        switch (i.op) {
        case op_addv: return s.sum(false, false);
        case op_saddlv: return s.sum(true, true);
        case op_uaddlv: return s.sum(true, false);
        case op_smaxv: return s.across([&](llvm::Value *a, llvm::Value *b) { return f.ir.CreateBinaryIntrinsic(on::smax, a, b); });
        case op_sminv: return s.across([&](llvm::Value *a, llvm::Value *b) { return f.ir.CreateBinaryIntrinsic(on::smin, a, b); });
        case op_umaxv: return s.across([&](llvm::Value *a, llvm::Value *b) { return f.ir.CreateBinaryIntrinsic(on::umax, a, b); });
        case op_uminv: return s.across([&](llvm::Value *a, llvm::Value *b) { return f.ir.CreateBinaryIntrinsic(on::umin, a, b); });
        default: return outcome::not_translated;
        }
    default: return s.three_registers();
    }
}

}  // namespace p18::arm64
