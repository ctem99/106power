// The family `mmx` of instructions.tsv: every instruction of MMX, SSE, SSE2 and SSSE3 with an MMX register, and emms.
// Page numbers are those of the PDF of Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B.
//
// MMn is the significand of the x87's physical register n, whatever TOP is; a write also fills the 16 bits above it with ones.
// Each of these instructions, one that only reads too, makes all registers valid and TOP 0; emms makes all empty and TOP 0
// (p. 3659 to 3661). A pending x87 exception comes first, as #MF (p. 986). All that can fault is done before the x87's state is
// written. Between two accesses to guest memory LLVM drops all but the last of the writes to it.
//
// A value is 64 bits in a general register; what needs lanes has it in the first half of an XMM register, and the other half
// is of no account. How the lanes lie there, and why the operations are done as they are: lift/sse_int.cpp, lift/sse3.cpp and
// lift/sse_cvt.cpp, which have the same for 128 bits.
#include <string>

#include <llvm/IR/IntrinsicsPowerPC.h>
#include <llvm/IR/MDBuilder.h>

#include "lift.h"
#include "routines/sse_cvt.h"
#include "routines/x87.h"

namespace p18 {
namespace {

using llvm::BasicBlock;
using llvm::Value;
namespace on = llvm::Intrinsic;

enum : u32 { rdi = 7, general_protection_fault = 13, floating_point_error = 16, simd_floating_point = 19 };
enum : u64 { x87_top = 0x3800, all_valid = 0xFF, all_empty = 0 };

struct mmx {
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    const operand &to, &from;
    Value *status = nullptr;

    mmx(frame &f, const insn &i) : f(f), i(i), ir(f.ir), to(i.operands[0]), from(i.operands[1]) {}

    llvm::Type *type(u32 bits) const { return ir.getIntNTy(bits); }
    u32 constant() const { return u32(i.operands[i.count - 1].value) & 0xFF; }
    Value *number(u64 v) const { return f.number(64, v); }

    // The x87's side.
    void wait() {
        status = f.field(offsetof(state, x87_status), type(64));
        f.trap_if(ir.CreateIsNotNull(ir.CreateAnd(status, number(x87_es))), floating_point_error);
    }
    outcome done(u64 tags = all_valid) const {
        f.set_field(offsetof(state, x87_status), ir.CreateAnd(status, number(~u64{x87_top})));
        f.set_field(offsetof(state, x87_tag), number(tags));
        return outcome::translated;
    }
    Value *mm(u32 n) const { return f.field(offsetof(state, x87) + n * sizeof(x87_value), type(64)); }
    outcome set(Value *v) const {
        const u64 at = offsetof(state, x87) + to.reg * sizeof(x87_value);
        f.set_field(at + offsetof(x87_value, significand), v);
        f.set_field(at + offsetof(x87_value, sign_exponent), number(0xFFFF));
        return done();
    }

    // A register, or memory of any alignment, with zeros above when it is shorter.
    Value *source(const operand &o) const {
        return o.kind == mmx_register ? mm(o.reg) : ir.CreateZExt(f.read(o), type(64));
    }
    Value *lanes(Value *v, u32 bits) const { return f.as(v, type(bits)); }
    Value *vector(Value *v, u32 bits) const {
        return lanes(f.insert(llvm::PoisonValue::get(f.xmm(0)->getType()), v, 0), bits);
    }
    Value *twice(Value *v, u32 bits) const { return lanes(ir.CreateVectorSplat(2, v), bits); }
    Value *joined(Value *a, Value *b, u32 bits) const {  // a the lower half
        return lanes(f.insert(f.insert(llvm::PoisonValue::get(f.xmm(0)->getType()), a, 0), b, 1), bits);
    }
    outcome low(Value *v) const { return set(f.extract(f.as_xmm(v), 0)); }
    static Value *all(Value *like, u64 v) { return llvm::ConstantInt::get(like->getType(), v); }
    Value *host(on::ID op, llvm::ArrayRef<Value *> v) const { return ir.CreateIntrinsic(op, v); }
    Value *zero(u32 bits) const { return llvm::Constant::getNullValue(llvm::FixedVectorType::get(type(bits), 128 / bits)); }

    // `make` gets the destination and the source, as numbers or as lanes.
    template <typename F> outcome whole(F make) const {
        Value *b = source(from);
        return set(make(mm(to.reg), b));
    }
    template <typename F> outcome made(u32 bits, F make) const {
        Value *b = source(from);
        return low(make(vector(mm(to.reg), bits), vector(b, bits)));
    }
    outcome each(u32 bits, llvm::Instruction::BinaryOps op) const {
        return made(bits, [&](Value *a, Value *b) { return ir.CreateBinOp(op, a, b); });
    }
    outcome each(u32 bits, on::ID op) const {
        return made(bits, [&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(op, a, b); });
    }
    outcome each(llvm::Instruction::BinaryOps op) const {
        return whole([&](Value *a, Value *b) { return ir.CreateBinOp(op, a, b); });
    }
    outcome compared(u32 bits, llvm::CmpInst::Predicate p) const {
        return made(bits, [&](Value *a, Value *b) { return ir.CreateSExt(ir.CreateICmp(p, a, b), a->getType()); });
    }
    outcome average(u32 bits) const {
        return made(bits, [&](Value *a, Value *b) {
            llvm::Type *narrow = a->getType(), *wide = llvm::VectorType::getExtendedElementVectorType(llvm::cast<llvm::VectorType>(narrow));
            Value *sum = ir.CreateAdd(ir.CreateAdd(ir.CreateZExt(a, wide), ir.CreateZExt(b, wide)), llvm::ConstantInt::get(wide, 1));
            return ir.CreateTrunc(ir.CreateLShr(sum, 1), narrow);
        });
    }

    // Moves.
    outcome move() const {                               // movd, movq, movntq: 32 bits get zeros above them, p. 1343
        if (to.kind == mmx_register)
            return set(source(from));
        f.write(to, ir.CreateTrunc(mm(from.reg), type(to.size)));
        return done();
    }
    outcome sign_mask() const {                          // bpermd: byte k of the mask names bit 7 - k, from the left, ISA p. 122
        Value *v = host(on::ppc_bpermd, {number(0x0008101820283038), mm(from.reg)});
        f.write(to, ir.CreateTrunc(v, type(to.size)));
        return done();
    }
    // maskmovq: the bytes whose mask byte has its top bit set go to [RDI], one by one, since the others may not be touched; "a
    // transition from x87 FPU to MMX technology state" also when none does, p. 1292
    outcome masked_store() const {
        operand o{};
        o.kind = memory, o.reg = rdi, o.index = no_register, o.scale = 1, o.segment = i.segment, o.size = 64;
        Value *at = f.address(o), *v = mm(to.reg), *all = ir.CreateAnd(mm(from.reg), number(0x8080808080808080));
        BasicBlock *before = ir.GetInsertBlock(), *store = f.new_block(), *after = f.new_block();
        ir.CreateCondBr(ir.CreateIsNull(all), after, store);
        ir.SetInsertPoint(store);
        llvm::PHINode *left = ir.CreatePHI(type(64), 2);
        Value *bit = ir.CreateAnd(ir.CreateBinaryIntrinsic(on::cttz, left, ir.getTrue()), number(56));
        f.guest_store(ir.CreateAdd(at, ir.CreateLShr(bit, 3)), ir.CreateTrunc(ir.CreateLShr(v, bit), type(8)));
        Value *rest = ir.CreateAnd(left, ir.CreateSub(left, number(1)));
        left->addIncoming(all, before);
        left->addIncoming(rest, ir.GetInsertBlock());
        ir.CreateCondBr(ir.CreateIsNull(rest), after, store);
        ir.SetInsertPoint(after);
        return done();
    }

    // Lanes set in another order.
    outcome unpack(u32 bits, bool high) const {          // from memory the lower ones take 32 bits only, p. 1801
        const int n = int(128 / bits), half = n / 2;
        std::vector<int> mask(u32(n), -1);
        for (int k = 0; k < half; k++)
            mask[u32(k)] = (high ? half / 2 : 0) + k / 2 + (k & 1 ? n : 0);
        return made(bits, [&](Value *a, Value *b) { return f.shuffle(a, b, mask); });
    }
    outcome four_words() const {                         // pshufw
        const int c = int(constant());
        Value *v = vector(source(from), 16);
        return low(f.shuffle(v, v, {c & 3, c >> 2 & 3, c >> 4 & 3, c >> 6, -1, -1, -1, -1}));
    }
    outcome insert_word() const {
        const u32 at = (constant() & 3) * 16;
        Value *v = ir.CreateZExt(f.read(from, 16), type(64));
        return set(ir.CreateOr(ir.CreateAnd(mm(to.reg), number(~(u64{0xFFFF} << at))), ir.CreateShl(v, at)));
    }
    outcome extract_word() const {
        Value *v = ir.CreateAnd(ir.CreateLShr(mm(from.reg), (constant() & 3) * 16), number(0xFFFF));
        f.write(to, ir.CreateTrunc(v, type(to.size)));
        return done();
    }
    outcome aligned_bytes() const {                      // palignr: the destination above the source, shifted right, p. 1505
        const u32 n = std::min(constant(), 16u);
        return whole([&](Value *a, Value *b) -> Value * {
            if (n >= 8)
                return n == 16 ? number(0) : ir.CreateLShr(a, 8 * (n - 8));
            return ir.CreateIntrinsic(on::fshr, {type(64)}, {a, b, number(8 * n)});
        });
    }
    // pshufb: bits 0 to 2 of a byte of the mask name a byte of the destination, bit 7 clears, p. 1711. vperm looks at 5 bits:
    // all four halves it can take from are the destination.
    outcome chosen_bytes() const {
        Value *b = vector(source(from), 8), *words = twice(mm(to.reg), 32);
        Value *v = host(on::ppc_altivec_vperm, {words, words, ir.CreateXor(b, all(b, 7))});
        return low(ir.CreateAnd(lanes(v, 8), ir.CreateNot(ir.CreateAShr(b, all(b, 7)))));
    }
    outcome pack(u32 bits, on::ID op) const {
        Value *b = source(from), *v = joined(mm(to.reg), b, bits), *r = lanes(host(op, {v, v}), 32);
        return low(f.shuffle(r, r, {1, 0, -1, -1}));
    }

    // Arithmetic.
    template <typename F> outcome paired(u32 bits, F make) const {    // each two neighbours, the destination's first
        const int n = int(128 / bits);
        std::vector<int> even(u32(n), -1), odd(u32(n), -1);
        for (int k = 0; k < n / 2; k++)
            even[u32(k)] = 2 * k, odd[u32(k)] = 2 * k + 1;
        Value *b = source(from), *v = joined(mm(to.reg), b, bits);
        return low(make(f.shuffle(v, v, even), f.shuffle(v, v, odd)));
    }
    outcome horizontal(u32 bits, llvm::Instruction::BinaryOps op) const {
        return paired(bits, [&](Value *a, Value *b) { return ir.CreateBinOp(op, a, b); });
    }
    outcome horizontal(u32 bits, on::ID op) const {
        return paired(bits, [&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(op, a, b); });
    }
    outcome high_product(on::ID even, on::ID odd) const {
        return made(16, [&](Value *a, Value *b) {
            Value *x = lanes(host(odd, {a, b}), 16), *y = lanes(host(even, {a, b}), 16);
            return f.shuffle(x, y, {1, 9, 3, 11, -1, -1, -1, -1});
        });
    }
    outcome differences() const {                        // psadbw, p. 1707
        return made(8, [&](Value *a, Value *b) {
            Value *d = ir.CreateSub(ir.CreateBinaryIntrinsic(on::umax, a, b), ir.CreateBinaryIntrinsic(on::umin, a, b));
            return host(on::ppc_altivec_vsum2sws, {host(on::ppc_altivec_vsum4ubs, {d, zero(32)}), zero(32)});
        });
    }
    outcome magnitude(u32 bits) const {
        return low(ir.CreateBinaryIntrinsic(on::abs, vector(source(from), bits), ir.getFalse()));
    }
    outcome signs(u32 bits) const {                      // psign, p. 1726
        return made(bits, [&](Value *a, Value *b) {
            Value *less = ir.CreateAShr(b, all(b, bits - 1));
            Value *v = ir.CreateSub(ir.CreateXor(a, less), less);
            return ir.CreateAnd(v, ir.CreateNot(ir.CreateSExt(ir.CreateICmpEQ(b, all(b, 0)), v->getType())));
        });
    }
    outcome byte_products() const {                      // pmaddubsw, p. 1600
        return made(16, [&](Value *a, Value *b) {
            Value *eight = all(a, 8);
            Value *low = ir.CreateMul(ir.CreateAnd(a, all(a, 0xFF)), ir.CreateAShr(ir.CreateShl(b, eight), eight));
            Value *high = ir.CreateMul(ir.CreateLShr(a, eight), ir.CreateAShr(b, eight));
            return ir.CreateBinaryIntrinsic(on::sadd_sat, low, high);
        });
    }
    outcome rounded_products() const {                   // pmulhrsw, p. 1664
        return made(16, [&](Value *a, Value *b) {
            return ir.CreateAdd(host(on::ppc_altivec_vmhraddshs, {a, b, all(a, 0xFFFF)}), all(a, 1));
        });
    }
    // The count is all 64 bits of the source; a large one clears the lanes, or fills them with the sign, p. 1732, 1744, 1756.
    outcome shift(u32 bits, llvm::Instruction::BinaryOps op) const {
        const bool sign = op == llvm::Instruction::AShr;
        auto shifted = [&](Value *v, Value *n) {         // n: of 64 bits and below `bits`
            if (bits == 64)
                return ir.CreateBinOp(op, v, n);
            Value *count = ir.CreateVectorSplat(128 / bits, ir.CreateTrunc(n, type(bits)));
            return f.extract(f.as_xmm(ir.CreateBinOp(op, vector(v, bits), count)), 0);
        };
        if (from.kind == immediate) {
            const u32 n = constant();
            return set(n >= bits && !sign ? number(0) : shifted(mm(to.reg), number(std::min(n, bits - 1))));
        }
        return whole([&](Value *v, Value *count) {
            if (sign)
                return shifted(v, ir.CreateBinaryIntrinsic(on::umin, count, number(bits - 1)));
            Value *r = shifted(v, ir.CreateAnd(count, number(bits - 1)));
            return ir.CreateSelect(ir.CreateICmpULT(count, number(bits)), r, number(0));
        });
    }

    // Conversions, as in lift/sse_cvt.cpp: by the POWER8 instruction for vectors, or by the routine when MXCSR asks for something
    // POWER8 lacks or a lane does not fit. Two lanes of 32 bits stand in both halves, so that no other number leaves a flag.
    Value *instruction(const std::string &name, Value *v) const {
        auto *type = llvm::FunctionType::get(v->getType(), {v->getType()}, false);
        llvm::CallInst *c = ir.CreateCall(type, llvm::InlineAsm::get(type, name + " ${0:x},${1:x}", "=^wa,^wa", true), {v});
        c->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());
        c->addFnAttr(llvm::Attribute::NoUnwind);
        c->addFnAttr(llvm::Attribute::WillReturn);
        return c;
    }
    // `what`: of the numbers of routines/sse_cvt.h; between 32-bit integers and singles, or from doubles to 32-bit integers
    Value *converted(Value *v, u64 what) const {
        const bool whole = what & cvt_from_integer, wide = what & cvt_from_double, truncate = what & cvt_truncate;
        BasicBlock *next = f.new_block(), *seldom = f.new_block(), *end = f.new_block();
        llvm::MDNode *unlikely = llvm::MDBuilder(ir.getContext()).createUnlikelyBranchWeights();
        const u64 look = mxcsr_pe << 7 | (whole ? 0 : u64{mxcsr_daz});
        Value *mode = ir.CreateAnd(f.field(offsetof(state, mxcsr), type(64)), number(look));
        ir.CreateCondBr(ir.CreateICmpNE(mode, number(look & mxcsr_masks)), seldom, next, unlikely);

        ir.SetInsertPoint(next);
        if (!whole) {                                    // above the largest that fits however it is rounded; twice: no sign
            Value *x = lanes(v, wide ? 64 : 32);
            const u64 most = wide ? 0x41DFFFFFFFC00000 : 0x4EFFFFFF;
            Value *unfit = host(wide ? on::ppc_altivec_vcmpgtud_p : on::ppc_altivec_vcmpgtuw_p,
                                {f.number(32, 1), ir.CreateShl(x, 1), all(x, 2 * most)});
            next = f.new_block();
            ir.CreateCondBr(ir.CreateIsNotNull(unfit), seldom, next, unlikely);
            ir.SetInsertPoint(next);
        }
        Value *usual = v;
        if (!whole && !truncate)
            usual = instruction(wide ? "xvrdpic" : "xvrspic", usual);
        usual = instruction(whole ? "xvcvsxwsp" : wide ? "xvcvdpsxws" : "xvcvspsxws", usual);
        ir.CreateBr(end);

        ir.SetInsertPoint(seldom);
        Value *other = f.call_with_state("p18_sse_convert", v->getType(), {number(what), v}, false);
        Value *mxcsr = f.field(offsetof(state, mxcsr), type(64));
        f.set_field(offsetof(state, mxcsr), ir.CreateAnd(mxcsr, number(mxcsr_raise - 1)));
        f.trap_if(ir.CreateICmpUGE(mxcsr, number(mxcsr_raise)), simd_floating_point);
        seldom = ir.GetInsertBlock();
        ir.CreateBr(end);

        ir.SetInsertPoint(end);
        llvm::PHINode *result = ir.CreatePHI(v->getType(), 2);
        result->addIncoming(usual, next);
        result->addIncoming(other, seldom);
        return result;
    }
    outcome singles() const {                            // cvtpi2ps: the upper half stays, p. 928
        Value *v = converted(f.as_xmm(twice(source(from), 64)), cvt_from_integer);
        f.set_xmm(to.reg, f.shuffle(v, f.xmm(to.reg), {0, 3}));
        return done();
    }
    outcome doubles() const {                            // cvtpi2pd: always exact
        Value *v = vector(source(from), 32);
        f.set_xmm(to.reg, instruction("xvcvsxwdp", f.as_xmm(f.shuffle(v, v, {0, 0, 1, 1}))));
        return from.kind == memory ? outcome::translated : done();
    }
    outcome from_singles(u64 how) const {                // cvtps2pi, cvttps2pi: 64 bits, of any alignment
        Value *v = from.kind == memory ? f.read(from, 64) : f.extract(f.xmm(from.reg), 0);
        return low(converted(f.as_xmm(twice(v, 64)), cvt_to_integer | how));
    }
    outcome from_doubles(u64 how) const {                // cvtpd2pi, cvttpd2pi: #GP when not aligned, p. 4146
        Value *v;
        if (from.kind == memory) {
            Value *at = f.address(from);
            f.trap_if(ir.CreateNot(f.test_aligned(at, 16)), general_protection_fault);
            v = f.guest_load(at, 128);
        } else {
            v = f.xmm(from.reg);
        }
        v = lanes(converted(f.as_xmm(v), cvt_from_double | cvt_to_integer | how), 32);
        return low(f.shuffle(v, v, {1, 3, -1, -1}));     // POWER8 has them in the upper halves of the doublewords
    }

    outcome lift() const;
};

outcome mmx::lift() const {
    using I = llvm::Instruction;
    using P = llvm::CmpInst;
    switch (i.op) {
    case op_emms: return done(all_empty);
    case op_movd: case op_movq: case op_movntq: return move();   // the hint not to keep the line in the cache is dropped
    case op_maskmovq: return masked_store();
    case op_movdq2q: return set(f.extract(f.xmm(from.reg), 0));
    case op_movq2dq:
        f.set_xmm(to.reg, f.insert(zero(64), mm(from.reg), 0));
        return done();
    case op_pmovmskb: return sign_mask();
    case op_pinsrw: return insert_word();
    case op_pextrw: return extract_word();
    case op_pshufw: return four_words();
    case op_pshufb: return chosen_bytes();
    case op_palignr: return aligned_bytes();
    case op_punpcklbw: return unpack(8, false);
    case op_punpcklwd: return unpack(16, false);
    case op_punpckldq: return unpack(32, false);
    case op_punpckhbw: return unpack(8, true);
    case op_punpckhwd: return unpack(16, true);
    case op_punpckhdq: return unpack(32, true);
    case op_packsswb: return pack(16, on::ppc_altivec_vpkshss);
    case op_packuswb: return pack(16, on::ppc_altivec_vpkshus);
    case op_packssdw: return pack(32, on::ppc_altivec_vpkswss);

    case op_pand: return each(I::And);
    case op_por: return each(I::Or);
    case op_pxor: return each(I::Xor);
    case op_pandn: return whole([&](Value *a, Value *b) { return ir.CreateAnd(ir.CreateNot(a), b); });

    case op_paddb: return each(8, I::Add);
    case op_paddw: return each(16, I::Add);
    case op_paddd: return each(32, I::Add);
    case op_paddq: return each(I::Add);
    case op_psubb: return each(8, I::Sub);
    case op_psubw: return each(16, I::Sub);
    case op_psubd: return each(32, I::Sub);
    case op_psubq: return each(I::Sub);
    case op_paddsb: return each(8, on::sadd_sat);
    case op_paddsw: return each(16, on::sadd_sat);
    case op_paddusb: return each(8, on::uadd_sat);
    case op_paddusw: return each(16, on::uadd_sat);
    case op_psubsb: return each(8, on::ssub_sat);
    case op_psubsw: return each(16, on::ssub_sat);
    case op_psubusb: return each(8, on::usub_sat);
    case op_psubusw: return each(16, on::usub_sat);
    case op_pminub: return each(8, on::umin);
    case op_pmaxub: return each(8, on::umax);
    case op_pminsw: return each(16, on::smin);
    case op_pmaxsw: return each(16, on::smax);
    case op_pavgb: return average(8);
    case op_pavgw: return average(16);
    case op_pcmpeqb: return compared(8, P::ICMP_EQ);
    case op_pcmpeqw: return compared(16, P::ICMP_EQ);
    case op_pcmpeqd: return compared(32, P::ICMP_EQ);
    case op_pcmpgtb: return compared(8, P::ICMP_SGT);
    case op_pcmpgtw: return compared(16, P::ICMP_SGT);
    case op_pcmpgtd: return compared(32, P::ICMP_SGT);
    case op_pabsb: return magnitude(8);
    case op_pabsw: return magnitude(16);
    case op_pabsd: return magnitude(32);
    case op_psignb: return signs(8);
    case op_psignw: return signs(16);
    case op_psignd: return signs(32);

    case op_phaddw: return horizontal(16, I::Add);
    case op_phaddd: return horizontal(32, I::Add);
    case op_phaddsw: return horizontal(16, on::sadd_sat);
    case op_phsubw: return horizontal(16, I::Sub);
    case op_phsubd: return horizontal(32, I::Sub);
    case op_phsubsw: return horizontal(16, on::ssub_sat);

    case op_pmullw: return each(16, I::Mul);
    case op_pmulhw: return high_product(on::ppc_altivec_vmulesh, on::ppc_altivec_vmulosh);
    case op_pmulhuw: return high_product(on::ppc_altivec_vmuleuh, on::ppc_altivec_vmulouh);
    case op_pmulhrsw: return rounded_products();
    case op_pmuludq:                                     // the lower 32 bits of each, p. 1684
        return whole([&](Value *a, Value *b) {
            return ir.CreateMul(ir.CreateAnd(a, number(0xFFFFFFFF)), ir.CreateAnd(b, number(0xFFFFFFFF)));
        });
    case op_pmaddwd:
        return made(16, [&](Value *a, Value *b) { return host(on::ppc_altivec_vmsumshm, {a, b, zero(32)}); });
    case op_pmaddubsw: return byte_products();
    case op_psadbw: return differences();

    case op_psllw: return shift(16, I::Shl);
    case op_pslld: return shift(32, I::Shl);
    case op_psllq: return shift(64, I::Shl);
    case op_psrlw: return shift(16, I::LShr);
    case op_psrld: return shift(32, I::LShr);
    case op_psrlq: return shift(64, I::LShr);
    case op_psraw: return shift(16, I::AShr);
    case op_psrad: return shift(32, I::AShr);

    case op_cvtpi2ps: return singles();
    case op_cvtpi2pd: return doubles();
    case op_cvtps2pi: return from_singles(0);
    case op_cvttps2pi: return from_singles(cvt_truncate);
    case op_cvtpd2pi: return from_doubles(0);
    case op_cvttpd2pi: return from_doubles(cvt_truncate);
    default: return outcome::not_translated;
    }
}

}  // namespace

outcome lift_mmx(frame &f, const insn &i) {
    mmx m(f, i);
    // cvtpi2pd from memory "does not cause a transition to MMX technology and does not take x87 FPU exceptions", p. 927
    if (i.op != op_cvtpi2pd || i.operands[1].kind != memory)
        m.wait();
    return m.lift();
}

}  // namespace p18
