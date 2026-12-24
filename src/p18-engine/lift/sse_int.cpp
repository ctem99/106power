// The family `sse_int` of instructions.tsv: the moves, logic, shuffles, packs, unpacks and integer arithmetic of SSE and
// SSE2 on XMM registers. Page numbers are those of the PDF of Intel's combined manual, 325462; "ISA" is the Power ISA 2.07B.
//
// Where LLVM has an operation of its own for the lanes, it is used. The POWER8 instructions called by name count bytes and
// halfwords from the left of the register, x86 numbers them from the right of each half: byte b of x86 is byte b ^ 7 of the
// register, halfword n is n ^ 3, word n is n ^ 1. So their "even" lanes are x86's odd ones, on hosts of either byte order.
#include <llvm/IR/IntrinsicsPowerPC.h>

#include "lift.h"

namespace p18 {
namespace {

using llvm::BasicBlock;
using llvm::Value;
namespace on = llvm::Intrinsic;

enum : u32 { rdi = 7, general_protection_fault = 13 };

struct sse {
    frame &f;
    const insn &i;
    llvm::IRBuilder<> &ir;
    const operand &to, &from;

    sse(frame &f, const insn &i) : f(f), i(i), ir(f.ir), to(i.operands[0]), from(i.operands[1]) {}

    llvm::Type *type(u32 bits) const { return ir.getIntNTy(bits); }
    Value *lanes(Value *v, u32 bits) const { return f.as(v, type(bits)); }
    Value *zero(u32 bits) const { return llvm::Constant::getNullValue(llvm::FixedVectorType::get(type(bits), 128 / bits)); }
    u32 constant() const { return u32(i.operands[i.count - 1].value) & 0xFF; }

    // "The address of a 128-bit packed memory operand must be aligned on a 16-byte boundary", p. 260 and 276; #GP, p. 3395
    Value *aligned(const operand &o) const {
        Value *at = f.address(o);
        f.trap_if(ir.CreateNot(f.test_aligned(at, 16)), general_protection_fault);
        return at;
    }
    Value *source(const operand &o) const { return o.kind == memory ? f.guest_load(aligned(o), 128) : f.xmm(o.reg); }

    outcome set(Value *v) const {
        f.set_xmm(to.reg, v);
        return outcome::translated;
    }
    outcome low(Value *v) const {                        // the rest of the register is cleared
        return set(f.insert(zero(64), ir.CreateZExt(v, type(64)), 0));
    }

    outcome move(bool tested) const {
        if (to.kind != memory)
            return set(tested ? source(from) : from.kind == memory ? f.read(from) : f.xmm(from.reg));
        f.guest_store(tested ? aligned(to) : f.address(to), f.xmm(from.reg));
        return outcome::translated;
    }
    // movd, movq, and movss, movsd with memory. To a register: "zero-extended to 128 bits", p. 1343
    outcome number() const {
        if (to.kind == xmm_register)
            return from.kind == xmm_register ? set(f.shuffle(f.xmm(from.reg), zero(64), {0, 2})) : low(f.read(from));
        f.write(to, f.extract(lanes(f.xmm(from.reg), to.size), 0));
        return outcome::translated;
    }
    outcome scalar(u32 bits) const {                     // between two registers the upper lanes stay, p. 1393, 1406
        if (to.kind == memory || from.kind == memory)
            return number();
        return bits == 64 ? shuffled(64, {2, 1}) : shuffled(32, {4, 1, 2, 3});
    }
    outcome half(u32 n) const {                          // movlps, movhps and their like: 8 bytes, the other half stays
        if (to.kind == memory)
            f.guest_store(f.address(to), f.extract(f.xmm(from.reg), n));
        else
            f.set_xmm(to.reg, f.insert(f.xmm(to.reg), f.read(from), n));
        return outcome::translated;
    }

    outcome shuffled(u32 bits, llvm::ArrayRef<int> mask) const {      // lanes of the destination, then of the source
        Value *b = lanes(source(from), bits);
        return set(f.shuffle(lanes(f.xmm(to.reg), bits), b, mask));
    }
    outcome rearranged(u32 bits, llvm::ArrayRef<int> mask) const {    // lanes of the source alone
        Value *b = lanes(source(from), bits);
        return set(f.shuffle(b, b, mask));
    }
    outcome four_words(int first) const {                // pshuflw, pshufhw: the other four are copied
        int mask[8];
        for (int k = 0; k < 8; k++)
            mask[k] = k / 4 == first / 4 ? first + int(constant() >> 2 * (k % 4) & 3) : k;
        return rearranged(16, mask);
    }
    outcome unpack(u32 bits, bool high) const {
        const int n = int(128 / bits);
        std::vector<int> mask;
        for (int k = high ? n / 2 : 0; k < (high ? n : n / 2); k++)
            mask.insert(mask.end(), {k, n + k});
        return shuffled(bits, mask);
    }
    outcome bytes(bool left) const {                     // pslldq, psrldq: more than 15 clears all, p. 1754
        const int n = int(std::min(constant(), 16u));
        int mask[16];
        for (int k = 0; k < 16; k++)
            mask[k] = left ? (k < n ? 16 : k - n) : k + n > 15 ? 16 : k + n;
        return set(f.shuffle(lanes(f.xmm(to.reg), 8), zero(8), mask));
    }

    // An operation on lanes: `make` gets the destination and the source.
    template <typename F> outcome made(u32 bits, F make) const {
        Value *b = lanes(source(from), bits);
        return set(make(lanes(f.xmm(to.reg), bits), b));
    }
    outcome each(u32 bits, llvm::Instruction::BinaryOps op) const {
        return made(bits, [&](Value *a, Value *b) { return ir.CreateBinOp(op, a, b); });
    }
    outcome each(u32 bits, on::ID op) const {
        return made(bits, [&](Value *a, Value *b) { return ir.CreateBinaryIntrinsic(op, a, b); });
    }
    outcome compared(u32 bits, llvm::CmpInst::Predicate p) const {
        return made(bits, [&](Value *a, Value *b) { return ir.CreateSExt(ir.CreateICmp(p, a, b), a->getType()); });
    }
    outcome average(u32 bits) const {                    // with one bit more than the lane has, p. 1516
        return made(bits, [&](Value *a, Value *b) {
            llvm::Type *narrow = a->getType(), *wide = llvm::VectorType::getExtendedElementVectorType(llvm::cast<llvm::VectorType>(narrow));
            Value *sum = ir.CreateAdd(ir.CreateAdd(ir.CreateZExt(a, wide), ir.CreateZExt(b, wide)), llvm::ConstantInt::get(wide, 1));
            return ir.CreateTrunc(ir.CreateLShr(sum, 1), narrow);
        });
    }

    // An instruction of the host by its name.
    Value *host(on::ID op, llvm::ArrayRef<Value *> v) const { return ir.CreateIntrinsic(op, v); }

    // The host packs lane n ^ 3 (or n ^ 1) of either register to the same number, from the left: x86's order but for the
    // two words of each half, which change places.
    outcome pack(u32 bits, on::ID op) const {
        return made(bits, [&](Value *a, Value *b) { return f.shuffle(lanes(host(op, {a, b}), 32), zero(32), {1, 0, 3, 2}); });
    }
    outcome high_product(on::ID even, on::ID odd) const {       // the upper halves of the eight products
        return made(16, [&](Value *a, Value *b) {
            Value *x = lanes(host(odd, {a, b}), 16), *y = lanes(host(even, {a, b}), 16);
            return f.shuffle(x, y, {1, 9, 3, 11, 5, 13, 7, 15});
        });
    }
    outcome differences() const {                        // psadbw: the sum of eight in each half, p. 1707
        return made(8, [&](Value *a, Value *b) {
            Value *d = ir.CreateSub(ir.CreateBinaryIntrinsic(on::umax, a, b), ir.CreateBinaryIntrinsic(on::umin, a, b));
            return host(on::ppc_altivec_vsum2sws, {host(on::ppc_altivec_vsum4ubs, {d, zero(32)}), zero(32)});
        });
    }

    // Shifts of lanes. The count is all 64 bits of the source's low half; a large one clears the lanes, or fills them with
    // the sign, p. 1732, 1744, 1756.
    outcome shift(u32 bits, llvm::Instruction::BinaryOps op) const {
        const bool sign = op == llvm::Instruction::AShr;
        llvm::Type *whole = lanes(zero(64), bits)->getType();
        if (from.kind == immediate) {
            u32 n = constant();
            if (n >= bits && !sign)
                return set(zero(64));
            return set(ir.CreateBinOp(op, lanes(f.xmm(to.reg), bits), llvm::ConstantInt::get(whole, std::min(n, bits - 1))));
        }
        Value *count = f.shuffle(source(from), zero(64), {0, 0}), *value = lanes(f.xmm(to.reg), bits);
        Value *most = llvm::ConstantInt::get(count->getType(), bits - 1);
        Value *n = sign ? ir.CreateBinaryIntrinsic(on::umin, count, most) : count;
        n = lanes(n, bits);
        n = f.shuffle(n, n, std::vector<int>(128 / bits, 0));
        if (sign)
            return set(ir.CreateBinOp(op, value, n));
        Value *v = ir.CreateBinOp(op, value, ir.CreateAnd(n, llvm::ConstantInt::get(whole, bits - 1)));
        return set(ir.CreateAnd(f.as_xmm(v), ir.CreateSExt(ir.CreateICmpULE(count, most), count->getType())));
    }

    // The top bits of the lanes as a number, lane 0's the lowest. vbpermq puts the bit that byte k of its mask names, counted
    // from the left, at bit 15 - k of the left half, and 0 for a name above 127 (ISA p. 344).
    Value *signs(Value *v, u32 bits) const {
        Value *mask = llvm::ConstantInt::get(llvm::FixedVectorType::get(type(8), 16), 0x80);
        for (u32 n = 0; n < 128 / bits; n++)
            mask = f.insert(mask, f.number(8, ((n + 1) * bits / 8 - 1 ^ 7) * 8), 15 - n ^ 7);
        return f.extract(host(on::ppc_altivec_vbpermq, {lanes(v, 8), mask}), 0);
    }
    outcome sign_mask(u32 bits) const {
        f.write(to, ir.CreateTrunc(signs(f.xmm(from.reg), bits), type(to.size)));
        return outcome::translated;
    }

    // maskmovdqu: the bytes whose mask byte has its top bit set go to [RDI], one by one, since the others may not be touched;
    // the address "does not need to be aligned", p. 1290
    outcome masked_store() const {
        operand o{};
        o.kind = memory, o.reg = rdi, o.index = no_register, o.scale = 1, o.segment = i.segment, o.size = 128;
        Value *at = f.address(o), *v = f.xmm(to.reg), *halves[] = {f.extract(v, 0), f.extract(v, 1)};
        Value *all = signs(f.xmm(from.reg), 8);
        BasicBlock *before = ir.GetInsertBlock(), *store = f.new_block(), *after = f.new_block();
        ir.CreateCondBr(ir.CreateICmpEQ(all, f.number(64, 0)), after, store);
        ir.SetInsertPoint(store);
        llvm::PHINode *left = ir.CreatePHI(type(64), 2);
        Value *n = ir.CreateBinaryIntrinsic(on::cttz, left, ir.getTrue());
        Value *half = ir.CreateSelect(ir.CreateICmpULT(n, f.number(64, 8)), halves[0], halves[1]);
        Value *byte = ir.CreateLShr(half, ir.CreateShl(ir.CreateAnd(n, f.number(64, 7)), 3));
        f.guest_store(ir.CreateAdd(at, n), ir.CreateTrunc(byte, type(8)));
        Value *rest = ir.CreateAnd(left, ir.CreateSub(left, f.number(64, 1)));
        left->addIncoming(all, before);
        left->addIncoming(rest, ir.GetInsertBlock());
        ir.CreateCondBr(ir.CreateICmpEQ(rest, f.number(64, 0)), after, store);
        ir.SetInsertPoint(after);
        return outcome::translated;
    }
};

}  // namespace

outcome lift_sse_int(frame &f, const insn &i) {
    using I = llvm::Instruction;
    using P = llvm::CmpInst;
    for (u32 k = 0; k < i.count; k++)
        if (i.operands[k].kind == mmx_register)          // the family mmx
            return outcome::not_translated;
    const sse s(f, i);
    const int c = i.count ? int(s.constant()) : 0;
    llvm::IRBuilder<> &ir = f.ir;
    switch (i.op) {
    case op_movaps: case op_movapd: case op_movdqa:
    case op_movntps: case op_movntpd: case op_movntdq:   // the hint not to keep the line in the cache is dropped
        return s.move(true);
    case op_movups: case op_movupd: case op_movdqu:
        return s.move(false);
    case op_movnti:
        f.write(s.to, f.read(s.from));
        return outcome::translated;
    case op_maskmovdqu: return s.masked_store();
    case op_movss: return s.scalar(32);
    case op_movsd: return s.scalar(64);
    case op_movd: case op_movq: return s.number();
    case op_movlps: case op_movlpd: return s.half(0);
    case op_movhps: case op_movhpd: return s.half(1);
    case op_movhlps: return s.shuffled(64, {3, 1});
    case op_movlhps: return s.shuffled(64, {0, 2});
    case op_movmskps: return s.sign_mask(32);
    case op_movmskpd: return s.sign_mask(64);
    case op_pmovmskb: return s.sign_mask(8);
    case op_pinsrw: {
        Value *v = f.read(s.from, 16);
        return s.set(f.insert(s.lanes(f.xmm(s.to.reg), 16), v, u32(c) & 7));
    }
    case op_pextrw:
        f.write(s.to, ir.CreateZExt(f.extract(s.lanes(f.xmm(s.from.reg), 16), u32(c) & 7), ir.getIntNTy(s.to.size)));
        return outcome::translated;

    case op_andps: case op_andpd: case op_pand: return s.each(64, I::And);
    case op_orps: case op_orpd: case op_por: return s.each(64, I::Or);
    case op_xorps: case op_xorpd: case op_pxor: return s.each(64, I::Xor);
    case op_andnps: case op_andnpd: case op_pandn:
        return s.made(64, [&](Value *a, Value *b) { return ir.CreateAnd(ir.CreateNot(a), b); });

    case op_shufps: return s.shuffled(32, {c & 3, c >> 2 & 3, 4 + (c >> 4 & 3), 4 + (c >> 6)});
    case op_shufpd: return s.shuffled(64, {c & 1, 2 + (c >> 1 & 1)});
    case op_pshufd: return s.rearranged(32, {c & 3, c >> 2 & 3, c >> 4 & 3, c >> 6});
    case op_pshuflw: return s.four_words(0);
    case op_pshufhw: return s.four_words(4);
    case op_punpcklbw: return s.unpack(8, false);
    case op_punpcklwd: return s.unpack(16, false);
    case op_punpckldq: case op_unpcklps: return s.unpack(32, false);
    case op_punpcklqdq: case op_unpcklpd: return s.unpack(64, false);
    case op_punpckhbw: return s.unpack(8, true);
    case op_punpckhwd: return s.unpack(16, true);
    case op_punpckhdq: case op_unpckhps: return s.unpack(32, true);
    case op_punpckhqdq: case op_unpckhpd: return s.unpack(64, true);
    case op_packsswb: return s.pack(16, on::ppc_altivec_vpkshss);
    case op_packuswb: return s.pack(16, on::ppc_altivec_vpkshus);
    case op_packssdw: return s.pack(32, on::ppc_altivec_vpkswss);

    case op_paddb: return s.each(8, I::Add);
    case op_paddw: return s.each(16, I::Add);
    case op_paddd: return s.each(32, I::Add);
    case op_paddq: return s.each(64, I::Add);
    case op_psubb: return s.each(8, I::Sub);
    case op_psubw: return s.each(16, I::Sub);
    case op_psubd: return s.each(32, I::Sub);
    case op_psubq: return s.each(64, I::Sub);
    case op_paddsb: return s.each(8, on::sadd_sat);
    case op_paddsw: return s.each(16, on::sadd_sat);
    case op_paddusb: return s.each(8, on::uadd_sat);
    case op_paddusw: return s.each(16, on::uadd_sat);
    case op_psubsb: return s.each(8, on::ssub_sat);
    case op_psubsw: return s.each(16, on::ssub_sat);
    case op_psubusb: return s.each(8, on::usub_sat);
    case op_psubusw: return s.each(16, on::usub_sat);
    case op_pminub: return s.each(8, on::umin);
    case op_pmaxub: return s.each(8, on::umax);
    case op_pminsw: return s.each(16, on::smin);
    case op_pmaxsw: return s.each(16, on::smax);
    case op_pavgb: return s.average(8);
    case op_pavgw: return s.average(16);
    case op_pcmpeqb: return s.compared(8, P::ICMP_EQ);
    case op_pcmpeqw: return s.compared(16, P::ICMP_EQ);
    case op_pcmpeqd: return s.compared(32, P::ICMP_EQ);
    case op_pcmpgtb: return s.compared(8, P::ICMP_SGT);
    case op_pcmpgtw: return s.compared(16, P::ICMP_SGT);
    case op_pcmpgtd: return s.compared(32, P::ICMP_SGT);

    case op_pmullw: return s.each(16, I::Mul);
    case op_pmulhw: return s.high_product(on::ppc_altivec_vmulesh, on::ppc_altivec_vmulosh);
    case op_pmulhuw: return s.high_product(on::ppc_altivec_vmuleuh, on::ppc_altivec_vmulouh);
    case op_pmuludq:                                     // of lanes 0 and 2
        return s.made(32, [&](Value *a, Value *b) { return s.host(on::ppc_altivec_vmulouw, {a, b}); });
    case op_pmaddwd:                                     // four times -32768 gives 80000000 on both, p. 1602
        return s.made(16, [&](Value *a, Value *b) { return s.host(on::ppc_altivec_vmsumshm, {a, b, s.zero(32)}); });
    case op_psadbw: return s.differences();

    case op_psllw: return s.shift(16, I::Shl);
    case op_pslld: return s.shift(32, I::Shl);
    case op_psllq: return s.shift(64, I::Shl);
    case op_psrlw: return s.shift(16, I::LShr);
    case op_psrld: return s.shift(32, I::LShr);
    case op_psrlq: return s.shift(64, I::LShr);
    case op_psraw: return s.shift(16, I::AShr);
    case op_psrad: return s.shift(32, I::AShr);
    case op_pslldq: return s.bytes(true);
    case op_psrldq: return s.bytes(false);
    default:
        return outcome::not_translated;
    }
}

}  // namespace p18
