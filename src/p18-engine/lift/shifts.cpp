// The family `shifts` of instructions.tsv: shl, shr, sar, rol, ror, rcl, rcr, shld, shrd, bt, bts, btr, btc, bsf, bsr and
// popcnt. The encodings of tzcnt and lzcnt are bsf and bsr here (the decoder names them so): the presented processor has
// neither. Page numbers are those of the PDF of Intel's combined manual, 325462.
//
// Flags the manual leaves undefined: after a shift by more than 1, OF is 0 and AF is 0 after every one; after a rotate by
// more than 1, OF stays, which costs nothing where all the others stay; bt and its kin change CF alone.
#include "lift.h"

namespace p18 {

using llvm::Value;

namespace {

// How far a shift or rotate goes: "masked to 5 bits (or 6 bits with a 64-bit operand)", p. 1893. i64.
Value *count_of(frame &f, const operand &by, u32 size) {
    return f.ir.CreateAnd(f.ir.CreateZExt(f.read(by, 8), f.ir.getInt64Ty()), f.number(64, size == 64 ? 63 : 31));
}

Value *bit(frame &f, Value *v, Value *n) { return f.ir.CreateTrunc(f.ir.CreateLShr(v, n), f.ir.getInt1Ty()); }
Value *bit(frame &f, Value *v, u32 n) { return bit(f, v, llvm::ConstantInt::get(v->getType(), n)); }
Value *is(frame &f, Value *count, u32 n) { return f.ir.CreateICmpEQ(count, f.number(64, n)); }

// Runs `set`, which sets flags, unless the count is 0: that changes none.
template <typename function> void unless_zero(frame &f, Value *count, function set) {
    if (auto *n = llvm::dyn_cast<llvm::ConstantInt>(count)) {
        if (!n->isZero())
            set();
        return;
    }
    llvm::BasicBlock *some = f.new_block(), *after = f.new_block();
    f.ir.CreateCondBr(is(f, count, 0), after, some);
    f.ir.SetInsertPoint(some);
    set();
    f.ir.CreateBr(after);
    f.ir.SetInsertPoint(after);
}

// The six flags as the word set_eflags takes.
Value *placed(frame &f, Value *v, u32 at) { return f.ir.CreateShl(f.ir.CreateZExt(v, f.ir.getInt64Ty()), at); }

// Below, a shift by a count that is 0 may give a value without meaning (LLVM's poison) for the bit that goes to CF: it is
// used only where unless_zero has seen that the count is not.

outcome shift(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    llvm::IRBuilder<> &ir = f.ir;
    llvm::Type *whole = ir.getInt64Ty(), *type = ir.getIntNTy(to.size);
    Value *count = count_of(f, i.operands[1], to.size), *a = f.read(to);
    // in 64 bits, where a count up to 31 is in range for the smaller operands too
    Value *v = i.op == op_sar ? ir.CreateSExt(a, whole) : ir.CreateZExt(a, whole);
    Value *moved = i.op == op_shl ? ir.CreateShl(v, count) : i.op == op_shr ? ir.CreateLShr(v, count) : ir.CreateAShr(v, count);
    Value *result = ir.CreateTrunc(moved, type);
    f.write(to, result);
    unless_zero(f, count, [&] {
        Value *cf, *of;                                  // CF: the last bit shifted out; OF: of a shift by 1, p. 1894, 1895
        if (i.op == op_shl) {
            cf = to.size == 64 ? bit(f, v, ir.CreateSub(f.number(64, 64), count)) : bit(f, moved, to.size);
            of = ir.CreateXor(bit(f, result, to.size - 1), cf);
        } else {
            Value *before = ir.CreateSub(count, f.number(64, 1));
            cf = ir.CreateTrunc(i.op == op_shr ? ir.CreateLShr(v, before) : ir.CreateAShr(v, before), ir.getInt1Ty());
            of = i.op == op_shr ? bit(f, a, to.size - 1) : ir.getFalse();
        }
        f.set_flags_result(result, cf, ir.getFalse(), ir.CreateSelect(is(f, count, 1), of, ir.getFalse()));
    });
    return outcome::translated;
}

// Operand 0 moves, and what comes in is from operand 1.
outcome double_shift(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    const u32 size = to.size;
    llvm::IRBuilder<> &ir = f.ir;
    llvm::Type *whole = ir.getInt64Ty(), *type = ir.getIntNTy(size);
    const bool left = i.op == op_shld;
    Value *count = count_of(f, i.operands[2], size), *a = f.read(to), *b = f.read(i.operands[1]), *result, *cf;
    if (size == 16) {
        // a count above 16 leaves result and flags undefined (p. 1929, 1932): the captured Intel processors go on with the
        // first operand again behind the second, 48 bits in all
        Value *v = ir.CreateOr(ir.CreateShl(ir.CreateZExt(b, whole), 16), ir.CreateMul(ir.CreateZExt(a, whole), f.number(64, 0x100000001)));
        Value *moved = left ? ir.CreateShl(v, count) : ir.CreateLShr(v, count);
        result = ir.CreateTrunc(left ? ir.CreateLShr(moved, 32) : moved, type);
        cf = left ? bit(f, moved, 48) : bit(f, v, ir.CreateSub(count, f.number(64, 1)));
    } else {
        Value *n = ir.CreateZExtOrTrunc(count, type);
        result = left ? ir.CreateIntrinsic(llvm::Intrinsic::fshl, {type}, {a, b, n}) : ir.CreateIntrinsic(llvm::Intrinsic::fshr, {type}, {b, a, n});
        cf = bit(f, a, left ? ir.CreateSub(f.number(size, size), n) : ir.CreateSub(n, f.number(size, 1)));
    }
    f.write(to, result);
    unless_zero(f, count, [&] {                          // OF: "set if a sign change occurred", p. 1930, 1933
        f.set_flags_result(result, cf, ir.getFalse(), ir.CreateAnd(is(f, count, 1), bit(f, ir.CreateXor(a, result), size - 1)));
    });
    return outcome::translated;
}

// rol, ror; rcl and rcr, which turn CF with the operand as one bit more. SF, ZF, AF and PF stay, p. 1826.
outcome rotate(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    const u32 size = to.size;
    llvm::IRBuilder<> &ir = f.ir;
    llvm::Type *whole = ir.getInt64Ty(), *type = ir.getIntNTy(size);
    const bool left = i.op == op_rol || i.op == op_rcl;
    Value *count = count_of(f, i.operands[1], size), *a = f.read(to), *result, *cf;
    if (i.op == op_rol || i.op == op_ror) {              // the intrinsics take the count modulo the size, as p. 1825 does
        result = ir.CreateIntrinsic(left ? llvm::Intrinsic::fshl : llvm::Intrinsic::fshr, {type}, {a, a, ir.CreateZExtOrTrunc(count, type)});
        cf = bit(f, result, left ? 0 : size - 1);
    } else {
        Value *carry = ir.CreateZExt(f.read_flag(flag::cf), whole), *v = ir.CreateZExt(a, whole), *turned;
        if (size == 64) {                                // 65 bits do not fit: the parts for a count of 1 to 63
            Value *before = ir.CreateSub(count, f.number(64, 1)), *rest = ir.CreateSub(f.number(64, 64), count), *one = f.number(64, 1);
            turned = left ? ir.CreateOr(ir.CreateOr(ir.CreateShl(v, count), ir.CreateShl(carry, before)), ir.CreateLShr(ir.CreateLShr(v, one), rest))
                          : ir.CreateOr(ir.CreateOr(ir.CreateLShr(v, count), ir.CreateShl(carry, rest)), ir.CreateShl(ir.CreateShl(v, one), rest));
            turned = ir.CreateSelect(is(f, count, 0), v, turned);
            cf = bit(f, v, left ? rest : before);
        } else {                                         // at most 33 bits, turned by at most 32
            v = ir.CreateOr(v, ir.CreateShl(carry, size));
            Value *n = size == 32 ? count : ir.CreateURem(count, f.number(64, size + 1)), *rest = ir.CreateSub(f.number(64, size + 1), n);
            turned = left ? ir.CreateOr(ir.CreateShl(v, n), ir.CreateLShr(v, rest)) : ir.CreateOr(ir.CreateLShr(v, n), ir.CreateShl(v, rest));
            cf = bit(f, turned, size);
        }
        result = ir.CreateTrunc(turned, type);
    }
    f.write(to, result);
    unless_zero(f, count, [&] {
        Value *top = bit(f, result, size - 1), *of = ir.CreateXor(top, left ? cf : bit(f, result, size - 2));
        of = ir.CreateSelect(is(f, count, 1), of, f.read_flag(flag::of));
        f.set_eflags(ir.CreateOr(placed(f, cf, at_cf), placed(f, of, at_of)), u64{1} << at_cf | u64{1} << at_of);
    });
    return outcome::translated;
}

// The address of the word a bit is in, of a bit string in memory: the offset in a register is signed and reaches beyond
// the operand (p. 816), by whole words from its address, all within the address size.
Value *word_of_bit(frame &f, const insn &i, Value *offset) {
    const operand &base = i.operands[0];
    llvm::IRBuilder<> &ir = f.ir;
    const u32 step = llvm::Log2_32(base.size);
    Value *away = ir.CreateShl(ir.CreateAShr(ir.CreateSExt(offset, ir.getInt64Ty()), step), step - 3), *at = f.address(base);
    if (i.address_size != 64) {
        Value *inside = f.offset(base), *segment = ir.CreateSub(at, inside);
        at = ir.CreateAdd(ir.CreateAnd(ir.CreateAdd(inside, away), f.number(64, (u64{1} << i.address_size) - 1)), segment);
    } else {
        at = ir.CreateAdd(at, away);
    }
    return f.opt.guest == mode_32 ? ir.CreateAnd(at, f.number(64, 0xFFFFFFFF)) : at;
}

outcome one_bit(frame &f, const insn &i) {
    const operand &base = i.operands[0], &offset = i.operands[1];
    llvm::IRBuilder<> &ir = f.ir;
    Value *n = f.read(offset, base.size), *at = nullptr;
    if (base.kind == memory)
        at = offset.kind == immediate ? f.address(base) : word_of_bit(f, i, n);
    const bool locked = i.prefixes & prefix_lock;
    Value *v = locked ? nullptr : at ? f.guest_load(at, base.size) : f.read(base);
    n = ir.CreateAnd(n, f.number(base.size, base.size - 1));
    if (i.op != op_bt) {
        Value *mask = ir.CreateShl(f.number(base.size, 1), n);
        if (locked) {
            v = i.op == op_btr ? f.guest_update(at, update::bit_and, ir.CreateNot(mask))
                               : f.guest_update(at, i.op == op_bts ? update::bit_or : update::bit_xor, mask);
            f.set_flag(flag::cf, bit(f, v, n));
            return outcome::translated;
        }
        Value *result = i.op == op_bts ? ir.CreateOr(v, mask) : i.op == op_btr ? ir.CreateAnd(v, ir.CreateNot(mask)) : ir.CreateXor(v, mask);
        if (at)
            f.guest_store(at, result);
        else
            f.write(base, result);
    }
    f.set_flag(flag::cf, bit(f, v, n));
    return outcome::translated;
}

// bsf, bsr. Of a source of 0 they leave the whole destination as it was, the upper half of a 32-bit one too. ZF says that it
// was 0; PF is that of the index, not of the source as p. 811 has it: so all captured processors do. The rest is 0.
outcome find_bit(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    llvm::IRBuilder<> &ir = f.ir;
    Value *v = f.read(i.operands[1]), *none = ir.CreateICmpEQ(v, f.number(to.size, 0)), *index;
    if (i.op == op_bsf)
        index = ir.CreateBinaryIntrinsic(llvm::Intrinsic::cttz, v, ir.getTrue());
    else
        index = ir.CreateXor(ir.CreateBinaryIntrinsic(llvm::Intrinsic::ctlz, v, ir.getTrue()), f.number(to.size, to.size - 1));
    const u32 written = to.size == 16 ? 16 : 64;
    f.set_gpr(to.reg, ir.CreateSelect(none, f.gpr(to.reg, written), ir.CreateZExtOrTrunc(index, ir.getIntNTy(written))));
    Value *odd = ir.CreateTrunc(ir.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, index), ir.getInt1Ty());
    f.set_eflags(ir.CreateOr(placed(f, none, at_zf), placed(f, ir.CreateSelect(none, ir.getTrue(), ir.CreateNot(odd)), at_pf)), six_flags);
    return outcome::translated;
}

// "OF, SF, ZF, AF, CF, PF are all cleared", but for ZF of a source of 0, p. 1694
outcome count_bits(frame &f, const insn &i) {
    llvm::IRBuilder<> &ir = f.ir;
    Value *v = f.read(i.operands[1]);
    f.write(i.operands[0], ir.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, v));
    f.set_eflags(placed(f, ir.CreateICmpEQ(v, f.number(i.operands[0].size, 0)), at_zf), six_flags);
    return outcome::translated;
}

}  // namespace

outcome lift_shifts(frame &f, const insn &i) {
    switch (i.op) {
    case op_shl: case op_shr: case op_sar:
        return shift(f, i);
    case op_shld: case op_shrd:
        return double_shift(f, i);
    case op_rol: case op_ror: case op_rcl: case op_rcr:
        return rotate(f, i);
    case op_bt: case op_bts: case op_btr: case op_btc:
        return one_bit(f, i);
    case op_bsf: case op_bsr:
        return find_bit(f, i);
    case op_popcnt:
        return count_bits(f, i);
    default:
        return outcome::not_translated;
    }
}

}  // namespace p18
