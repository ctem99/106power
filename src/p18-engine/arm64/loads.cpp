// The family `loads` of forms.tsv: loads and stores of one register and of two, of general and of SIMD&FP registers, literals and
// prefetch. None has an order of its own, so none has a barrier: POWER8 keeps what arm64 keeps between plain accesses, the order of
// accesses to one place and that which an address, a number or a branch carries (Power ISA 2.07B, book II, 1.7.1).
#include "frame.h"

namespace p18::arm64 {

using llvm::Value;

static Value *into_register(frame &f, const insn &i, Value *v) {     // of a load, for a general register
    return i.sign ? f.ir.CreateSExt(v, f.ir.getIntNTy(i.size)) : f.ir.CreateZExtOrTrunc(v, f.ir.getIntNTy(i.size));
}

static Value *into_vector(frame &f, Value *v) {          // the rest of the register is cleared
    if (v->getType()->isVectorTy())
        return v;
    return f.insert(llvm::ConstantAggregateZero::get(llvm::FixedVectorType::get(f.ir.getInt64Ty(), 2)), f.ir.CreateZExt(v, f.ir.getInt64Ty()), 0);
}

static Value *stored(frame &f, const insn &i, u32 r) {   // what a store of register r writes
    if (!i.vector)
        return f.x(r, i.bits);
    return i.bits == 128 ? f.v(r) : f.ir.CreateTrunc(f.extract(f.v(r), 0), f.ir.getIntNTy(i.bits));
}

static void put(frame &f, const insn &i, u32 r, Value *v) {
    if (i.vector)
        f.set_v(r, into_vector(f, v));
    else
        f.set_x(r, into_register(f, i, v));
}

static void pair(frame &f, const insn &i) {
    Value *moved, *at = f.address(i, &moved), *after = f.ir.CreateAdd(at, f.number(64, i.bits / 8));
    const bool numbers = !i.vector, whole = i.bits == 64 && numbers && i.rn != sp && i.rn != 29;
    if (i.op == op_store_pair) {
        Value *a = stored(f, i, i.rd), *b = stored(f, i, i.ra);
        if (numbers && i.bits == 32) {                   // one access, as it is whole for all processors at a multiple of 8
            Value *high = f.ir.CreateShl(f.ir.CreateZExt(b, f.ir.getInt64Ty()), 32);
            f.guest_store(at, f.ir.CreateOr(f.ir.CreateZExt(a, f.ir.getInt64Ty()), high));
        } else if (numbers) {
            f.store_two(at, a, b, whole);
        } else {
            f.guest_store(at, a);
            f.guest_store(after, b);
        }
        if (moved)
            f.set_x(i.rn, moved);
        return;
    }
    Value *a, *b;
    if (numbers && i.bits == 32) {
        Value *both = f.guest_load(at, 64);
        a = f.ir.CreateTrunc(both, f.ir.getInt32Ty());
        b = f.ir.CreateTrunc(f.ir.CreateLShr(both, 32), f.ir.getInt32Ty());
    } else if (numbers) {
        std::tie(a, b) = f.load_two(at, whole);
    } else {
        a = f.guest_load(at, i.bits);
        b = f.guest_load(after, i.bits);
    }
    if (moved)
        f.set_x(i.rn, moved);
    put(f, i, i.rd, a);
    put(f, i, i.ra, b);
}

outcome lift_loads(frame &f, const insn &i) {
    if (i.op == op_prfm)                                 // a hint
        return outcome::translated;
    if (i.op == op_load_pair || i.op == op_store_pair) {
        pair(f, i);
        return outcome::translated;
    }
    Value *moved, *at = f.address(i, &moved);
    if (i.op == op_store) {
        f.guest_store(at, stored(f, i, i.rd));
        if (moved)
            f.set_x(i.rn, moved);
        return outcome::translated;
    }
    Value *v = f.guest_load(at, i.bits);
    if (moved)
        f.set_x(i.rn, moved);
    put(f, i, i.rd, v);
    return outcome::translated;
}

}  // namespace p18::arm64
