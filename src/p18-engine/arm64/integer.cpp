// The family `integer` of forms.tsv: numbers in general registers, flags, addresses made from the instruction's own, CRC-32, and
// the signing of pointers. No pointer is signed: pac* leaves the pointer as it is, aut* takes it as it is, and xpac* removes what a
// signature would have put there. So a pointer is at every time what it is without its signature.
#include "frame.h"

namespace p18::arm64 {

using llvm::Value;

// 0 that hangs on the register: "and x, x, xzr" and "eor x, x, x" carry the order of a load to what is made from them (ARM B2.3,
// Data dependency), which LLVM would lose. POWER8 keeps it for xor (Power ISA 2.07B, book II, 1.7.1).
static Value *nothing_of(frame &f, Value *v) {
    Value *w = f.ir.CreateZExt(v, f.ir.getInt64Ty());
    llvm::FunctionType *t = llvm::FunctionType::get(w->getType(), {w->getType()}, false);
    llvm::CallInst *c = f.ir.CreateCall(t, llvm::InlineAsm::get(t, "xor $0,$1,$1", "=r,r", false), {w});
    c->setDoesNotThrow();
    return f.ir.CreateTrunc(c, v->getType());
}

static void logic(frame &f, const insn &i) {
    Value *a = f.x(i.rn, i.size), *b = f.second(i), *v;
    const bool same = i.layout == layout_log_shift && i.rn == i.rm && !i.amount && i.rn != zero;
    const bool with_zero = i.layout == layout_log_shift && (i.rn == zero) != (i.rm == zero);
    switch (i.op) {
    case op_bic:
    case op_bics: b = f.ir.CreateNot(b); [[fallthrough]];
    case op_and:
    case op_ands: v = with_zero && i.op != op_bic && i.op != op_bics ? nothing_of(f, i.rn == zero ? b : a) : f.ir.CreateAnd(a, b); break;
    case op_orn: b = f.ir.CreateNot(b); [[fallthrough]];
    case op_orr: v = f.ir.CreateOr(a, b); break;
    case op_eon: b = f.ir.CreateNot(b); [[fallthrough]];
    default: v = same && i.op == op_eor ? nothing_of(f, a) : f.ir.CreateXor(a, b);
    }
    f.set_x(i.rd, v);
    if (i.op == op_ands || i.op == op_bics)
        f.set_flags_logic(v);
}

static void sum(frame &f, const insn &i) {
    Value *a = f.x(i.rn, i.size), *b = f.second(i);
    const bool add = i.op == op_add || i.op == op_adds;
    Value *v = add ? f.ir.CreateAdd(a, b) : f.ir.CreateSub(a, b);
    f.set_x(i.rd, v);
    if (i.op == op_adds)
        f.set_flags_add(a, b, v);
    else if (i.op == op_subs)
        f.set_flags_sub(a, b, v);
}

static void sum_with_carry(frame &f, const insn &i) {
    Value *a = f.x(i.rn, i.size), *b = f.x(i.rm, i.size), *c = f.read_flag(flag::c);
    const bool add = i.op == op_adc || i.op == op_adcs;
    Value *in = add ? c : f.ir.CreateNot(c), *part = f.ir.CreateZExt(in, a->getType());
    Value *v = add ? f.ir.CreateAdd(f.ir.CreateAdd(a, b), part) : f.ir.CreateSub(f.ir.CreateSub(a, b), part);
    f.set_x(i.rd, v);
    if (i.op == op_adcs)
        f.set_flags_add(a, b, v, in);
    else if (i.op == op_sbcs)
        f.set_flags_sub(a, b, v, in);
}

static void bit_field(frame &f, const insn &i) {
    const u32 r = i.amount, s = u32(i.value), size = i.size;
    Value *from = f.x(i.rn, size), *part;
    // s >= r: bits r to s go to the bottom; else bits 0 to s go up to bit size - r
    const u32 width = s >= r ? s - r + 1 : s + 1, up = s >= r ? 0 : size - r, down = s >= r ? r : 0;
    if (i.op == op_bfm) {
        const u64 mask = (width == 64 ? ~u64{0} : (u64{1} << width) - 1) << up;
        part = up ? f.ir.CreateShl(from, up) : f.ir.CreateLShr(from, down);
        f.set_x(i.rd, f.ir.CreateOr(f.ir.CreateAnd(f.x(i.rd, size), f.number(size, ~mask)), f.ir.CreateAnd(part, f.number(size, mask))));
        return;
    }
    const u32 left = size - width - down;                // the field to the top, and back to its place
    part = f.ir.CreateShl(from, left);
    const u32 back = size - width - up;
    f.set_x(i.rd, i.op == op_sbfm ? f.ir.CreateAShr(part, back) : f.ir.CreateLShr(part, back));
}

// ARM C6.2, SDIV and UDIV: a divide by 0 gives 0, the lowest number divided by -1 itself; POWER8 leaves both undefined.
static void divide(frame &f, const insn &i) {
    Value *a = f.x(i.rn, i.size), *b = f.x(i.rm, i.size), *none = f.number(i.size, 0), *one = f.number(i.size, 1);
    Value *by_zero = f.ir.CreateICmpEQ(b, none);
    if (i.op == op_udiv) {
        f.set_x(i.rd, f.ir.CreateSelect(by_zero, none, f.ir.CreateUDiv(a, f.ir.CreateSelect(by_zero, one, b))));
        return;
    }
    Value *by_minus_one = f.ir.CreateICmpEQ(b, f.number(i.size, ~u64{0}));
    Value *v = f.ir.CreateSDiv(a, f.ir.CreateSelect(f.ir.CreateOr(by_zero, by_minus_one), one, b));
    f.set_x(i.rd, f.ir.CreateSelect(by_zero, none, f.ir.CreateSelect(by_minus_one, f.ir.CreateNeg(a), v)));
}

static void two_sources(frame &f, const insn &i) {
    if (i.op == op_udiv || i.op == op_sdiv)
        return divide(f, i);
    if (i.op == op_pacga)                                // a code of a pointer and a number: only pacga makes it again, to compare
        return f.set_x(i.rd, f.number(64, 0));
    if (i.op >= op_crc32b && i.op <= op_crc32x) {
        const char size = form_mnemonic(i.form)[i.op == op_crc32cb || i.op == op_crc32ch || i.op == op_crc32cw || i.op == op_crc32cx ? 6 : 5];
        const bool castagnoli = form_mnemonic(i.form)[5] == 'c';
        const u64 bytes = size == 'b' ? 1 : size == 'h' ? 2 : size == 'w' ? 4 : 8;
        Value *v = f.call(castagnoli ? "p18_arm64_crc32c" : "p18_arm64_crc32", f.ir.getInt64Ty(),
                          {f.ir.CreateZExt(f.x(i.rn, 32), f.ir.getInt64Ty()), f.x(i.rm), f.number(64, bytes)});
        return f.set_x(i.rd, f.ir.CreateTrunc(v, f.ir.getInt32Ty()));
    }
    Value *a = f.x(i.rn, i.size), *by = f.ir.CreateAnd(f.x(i.rm, i.size), f.number(i.size, i.size - 1)), *v;
    switch (i.op) {
    case op_lslv: v = f.ir.CreateShl(a, by); break;
    case op_lsrv: v = f.ir.CreateLShr(a, by); break;
    case op_asrv: v = f.ir.CreateAShr(a, by); break;
    default: v = f.ir.CreateIntrinsic(llvm::Intrinsic::fshr, {a->getType()}, {a, a, by});
    }
    f.set_x(i.rd, v);
}

static Value *swapped(frame &f, Value *v, u32 within) {  // the bytes of each part of so many bits in the other order
    const u32 bits = v->getType()->getIntegerBitWidth();
    Value *all = f.ir.CreateUnaryIntrinsic(llvm::Intrinsic::bswap, v);
    if (within == bits)
        return all;
    if (within == 32)                                    // rev32 of 64 bits
        return f.ir.CreateIntrinsic(llvm::Intrinsic::fshl, {v->getType()}, {all, all, f.number(bits, 32)});
    const u64 low = 0x00FF00FF00FF00FF;
    return f.ir.CreateOr(f.ir.CreateShl(f.ir.CreateAnd(v, f.number(bits, low)), 8), f.ir.CreateAnd(f.ir.CreateLShr(v, 8), f.number(bits, low)));
}

// The signature lies in bits 54 to 48, and what is to be there is bit 55 (ARM D8.10, with 48 bits of address and an ignored top
// byte: arm64 Linux). Darwin's, with 47 bits and for code the top byte too, belongs to the reader of its programs.
static Value *without_signature(frame &f, Value *v) {
    const u64 field = 0x7Full << 48;
    Value *high = f.ir.CreateICmpNE(f.ir.CreateAnd(v, f.number(64, u64{1} << 55)), f.number(64, 0));
    return f.ir.CreateSelect(high, f.ir.CreateOr(v, f.number(64, field)), f.ir.CreateAnd(v, f.number(64, ~field)));
}

static void one_source(frame &f, const insn &i) {
    Value *a = f.x(i.rn, i.size), *v;
    switch (i.op) {
    case op_sign: return;
    case op_xpaci:
    case op_xpacd: v = without_signature(f, f.x(i.rd)); break;
    case op_rbit: v = f.ir.CreateUnaryIntrinsic(llvm::Intrinsic::bitreverse, a); break;
    case op_rev16: v = swapped(f, a, 16); break;
    case op_rev32: v = swapped(f, a, 32); break;
    case op_rev:
    case op_rev64: v = swapped(f, a, i.size); break;
    case op_clz: v = f.ir.CreateBinaryIntrinsic(llvm::Intrinsic::ctlz, a, f.ir.getFalse()); break;
    default: {                                           // cls: how many bits below the sign are like it
        Value *unlike = f.ir.CreateXor(a, f.ir.CreateAShr(a, i.size - 1));
        v = f.ir.CreateSub(f.ir.CreateBinaryIntrinsic(llvm::Intrinsic::ctlz, unlike, f.ir.getFalse()), f.number(i.size, 1));
    }
    }
    f.set_x(i.rd, v);
}

static void three_sources(frame &f, const insn &i) {
    llvm::Type *i64 = f.ir.getInt64Ty(), *i128 = f.ir.getInt128Ty();
    if (i.op == op_smulh || i.op == op_umulh) {
        auto wide = [&](Value *v) { return i.op == op_smulh ? f.ir.CreateSExt(v, i128) : f.ir.CreateZExt(v, i128); };
        return f.set_x(i.rd, f.ir.CreateTrunc(f.ir.CreateLShr(f.ir.CreateMul(wide(f.x(i.rn)), wide(f.x(i.rm))), 64), i64));
    }
    Value *a, *b;
    if (i.op == op_madd || i.op == op_msub) {
        a = f.x(i.rn, i.size), b = f.x(i.rm, i.size);
    } else {
        auto wide = [&](Value *v) { return i.op == op_smaddl || i.op == op_smsubl ? f.ir.CreateSExt(v, i64) : f.ir.CreateZExt(v, i64); };
        a = wide(f.x(i.rn, 32)), b = wide(f.x(i.rm, 32));
    }
    Value *product = f.ir.CreateMul(a, b), *to = f.x(i.ra, i.size);
    f.set_x(i.rd, i.op == op_madd || i.op == op_smaddl || i.op == op_umaddl ? f.ir.CreateAdd(to, product) : f.ir.CreateSub(to, product));
}

static void select(frame &f, const insn &i) {
    Value *a = f.x(i.rn, i.size), *b = f.x(i.rm, i.size), *when = f.condition(i.condition);
    if (i.op == op_csinc)
        b = f.ir.CreateAdd(b, f.number(i.size, 1));
    else if (i.op == op_csinv)
        b = f.ir.CreateNot(b);
    else if (i.op == op_csneg)
        b = f.ir.CreateNeg(b);
    f.set_x(i.rd, f.ir.CreateSelect(when, a, b));
}

// rmif puts bits of a number into the flags that its mask names; setf8 and setf16 make N, Z and V of a small number (ARM C6.2).
static void flags_of_register(frame &f, const insn &i) {
    if (i.op == op_rmif) {
        Value *v = f.x(i.rn), *turned = f.ir.CreateIntrinsic(llvm::Intrinsic::fshr, {v->getType()}, {v, v, f.number(64, i.amount)});
        const u64 mask = u64{i.nzcv} << at_v;
        return f.set_nzcv(f.ir.CreateOr(f.ir.CreateAnd(f.nzcv(), f.number(64, ~mask)), f.ir.CreateAnd(f.ir.CreateShl(turned, at_v), f.number(64, mask))));
    }
    const u32 bits = i.op == op_setf8 ? 8 : 16;
    Value *v = f.x(i.rn, 32), *part = f.ir.CreateTrunc(v, f.ir.getIntNTy(bits));
    Value *n = f.ir.CreateLShr(v, bits - 1), *over = f.ir.CreateXor(f.ir.CreateLShr(v, bits), n);
    auto put = [&](Value *bit, u32 at) { return f.ir.CreateShl(f.ir.CreateZExt(f.ir.CreateAnd(bit, f.number(32, 1)), f.ir.getInt64Ty()), at); };
    Value *z = f.ir.CreateShl(f.ir.CreateZExt(f.ir.CreateICmpEQ(part, f.number(bits, 0)), f.ir.getInt64Ty()), at_z);
    Value *c = f.ir.CreateAnd(f.nzcv(), f.number(64, u64{1} << at_c));
    f.set_nzcv(f.ir.CreateOr(f.ir.CreateOr(put(n, at_n), put(over, at_v)), f.ir.CreateOr(z, c)));
}

outcome lift_integer(frame &f, const insn &i) {
    switch (i.layout) {
    case layout_log_imm:
    case layout_log_shift: logic(f, i); break;
    case layout_addsub_imm:
    case layout_addsub_shift:
    case layout_addsub_ext: sum(f, i); break;
    case layout_addsub_carry: sum_with_carry(f, i); break;
    case layout_pcreladdr: f.set_x(i.rd, f.number(64, (i.op == op_adrp ? f.pc & -4096ull : f.pc) + u64(i.value))); break;
    case layout_movewide:
        if (i.op == op_movk)
            f.set_x(i.rd, f.ir.CreateOr(f.ir.CreateAnd(f.x(i.rd, i.size), f.number(i.size, ~(0xFFFFull << i.amount))), f.number(i.size, u64(i.value))));
        else
            f.set_x(i.rd, f.number(i.size, i.op == op_movn ? ~u64(i.value) : u64(i.value)));
        break;
    case layout_bitfield: bit_field(f, i); break;
    case layout_extract:
        f.set_x(i.rd, f.ir.CreateIntrinsic(llvm::Intrinsic::fshr, {f.ir.getIntNTy(i.size)}, {f.x(i.rn, i.size), f.x(i.rm, i.size), f.number(i.size, i.amount)}));
        break;
    case layout_dp_2src: two_sources(f, i); break;
    case layout_dp_1src: one_source(f, i); break;
    case layout_dp_3src: three_sources(f, i); break;
    case layout_condsel: select(f, i); break;
    case layout_condcmp_imm:
    case layout_condcmp_reg: {
        Value *when = f.condition(i.condition);
        f.set_flags_if(when, f.x(i.rn, i.size), f.second(i), i.op == op_ccmn, i.nzcv);
        break;
    }
    case layout_rmif:
    case layout_setf: flags_of_register(f, i); break;
    default: return outcome::not_translated;
    }
    return outcome::translated;
}

}  // namespace p18::arm64
