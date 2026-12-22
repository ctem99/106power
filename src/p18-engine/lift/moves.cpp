// The family `moves` of instructions.tsv: mov, movzx, movsx, movsxd, lea, xchg, bswap, push, pop, cbw to cqo, cmovcc,
// setcc. Page numbers are those of the PDF of Intel's combined manual, 325462.
#include "lift.h"

namespace p18 {

using llvm::Value;

static outcome push(frame &f, const insn &i) {
    Value *v = f.read(i.operands[0], i.size);            // before RSP moves: push rsp stores the old one
    Value *sp = f.moved_sp(f.sp(), -s64{i.size} / 8);
    f.guest_store(sp, v);
    f.set_sp(sp);
    return outcome::translated;
}

static outcome pop(frame &f, const insn &i) {
    const operand &to = i.operands[0];
    Value *v = f.guest_load(f.sp(), i.size), *sp = f.moved_sp(f.sp(), i.size / 8);
    if (to.kind == memory) {
        f.guest_store(f.address(to, i.size / 8), v);           // its address is made with the new RSP
        f.set_sp(sp);
    } else {
        f.set_sp(sp);                                    // first: pop rsp leaves what was popped
        f.write(to, v);
    }
    return outcome::translated;
}

static outcome exchange(frame &f, const insn &i) {
    const operand &a = i.operands[0], &b = i.operands[1];
    if (a.kind == memory || b.kind == memory) {          // locked with or without the prefix
        const operand &m = a.kind == memory ? a : b, &r = a.kind == memory ? b : a;
        f.write(r, f.guest_exchange(f.address(m), f.read(r)));
        return outcome::translated;
    }
    Value *x = f.read(a), *y = f.read(b);
    f.write(a, y);
    f.write(b, x);
    return outcome::translated;
}

outcome lift_moves(frame &f, const insn &i) {
    const operand &to = i.operands[0], &from = i.operands[1];
    llvm::IRBuilder<> &ir = f.ir;
    if (i.op >= op_cmovo && i.op <= op_cmovg) {          // memory is read, and 32 bits clear the upper half, in any case
        Value *v = f.read(from);
        f.write(to, ir.CreateSelect(f.condition(i.op - op_cmovo), v, f.read(to)));
        return outcome::translated;
    }
    if (i.op >= op_seto && i.op <= op_setg) {
        f.write(to, ir.CreateZExt(f.condition(i.op - op_seto), ir.getInt8Ty()));
        return outcome::translated;
    }
    switch (i.op) {
    case op_mov:
        f.write(to, f.read(from, to.size));              // an immediate of 32 bits goes to 64 with its sign
        return outcome::translated;
    case op_movzx:
        f.write(to, ir.CreateZExt(f.read(from), ir.getIntNTy(to.size)));
        return outcome::translated;
    case op_movsx:
    case op_movsxd:                                      // without REX.W a plain move
        f.write(to, f.read(from, to.size));
        return outcome::translated;
    case op_lea:
        f.write(to, ir.CreateTrunc(f.offset(from), ir.getIntNTy(to.size)));
        return outcome::translated;
    case op_xchg:
        return exchange(f, i);
    case op_bswap:                                       // 16 bits: undefined by the manual; every captured processor gives 0
        f.write(to, to.size == 16 ? f.number(16, 0) : ir.CreateUnaryIntrinsic(llvm::Intrinsic::bswap, f.read(to)));
        return outcome::translated;
    case op_push:
        return push(f, i);
    case op_pop:
        return pop(f, i);
    case op_cbw:
    case op_cwde:
    case op_cdqe:
        f.set_gpr(0, ir.CreateSExt(f.gpr(0, i.size / 2), ir.getIntNTy(i.size)));
        return outcome::translated;
    case op_cwd:
    case op_cdq:
    case op_cqo:
        f.set_gpr(2, ir.CreateAShr(f.gpr(0, i.size), i.size - 1));
        return outcome::translated;
    default:                                             // pusha, popa: 32-bit programs only
        return outcome::not_translated;
    }
}

}  // namespace p18
