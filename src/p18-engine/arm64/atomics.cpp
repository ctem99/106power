// The family `atomics` of forms.tsv: loads that acquire and stores that release, exclusive accesses, and the atomic instructions of
// Armv8.1 (LSE).
//
// The order (ARM B2.3, Barrier-ordered-before): what comes after an acquire stays after its load, what comes before a release stays
// before its store, and an acquire stays after an earlier release, but LDAPR's. POWER8:
//   acquire            sync; the load; lwsync        the sync is for the earlier release
//   acquire of LDAPR   the load; lwsync
//   release            lwsync; the store
// lwsync orders all pairs but a store before a load (Power ISA 2.07B, book II, 4.4.3). With acquire and release both, an atomic
// instruction also keeps every earlier access before every later one, which the sync does.
// What this does not give, as arm64 does: that all processors see the stores of others in one order, where neither a load that
// acquires nor a full barrier stands between the two loads. order::barrier_strict does: it writes sync for each lwsync.
#include "frame.h"

namespace p18::arm64 {

using llvm::Value;

static const char *light(const frame &f, bool first) {
    const bool strict = f.opt.order == order::barrier_strict;
    return first ? (strict ? "sync\n" : "lwsync\n") : strict ? "\n\tsync" : "\n\tlwsync";
}

void frame::before(u32 order, bool loads) {
    if (loads && order & order_acquire)
        barrier("sync");
    else if (order & order_release)
        barrier(opt.order == order::barrier_strict ? "sync" : "lwsync");
}

void frame::after(u32 order) {
    if (order & (order_acquire | order_acquire_pc))
        barrier(opt.order == order::barrier_strict ? "sync" : "lwsync");
}

Value *frame::atomic(Value *at, update how, Value *v, Value *expected, u32 order) {
    return guest_update(at, how, v, expected, order & order_acquire ? "sync\n" : order & order_release ? light(*this, true) : "",
                        order & order_acquire ? light(*this, false) : "");
}

Value *frame::compare_two(Value *at, Value *v, Value *expected, u32 order) {
    return guest_compare_128(at, v, expected, order & order_acquire ? "sync\n" : order & order_release ? light(*this, true) : "",
                             order & order_acquire ? light(*this, false) : "");
}

Value *frame::exclusive_key(Value *at, u32 bytes) {
    return ir.CreateXor(at, number(64, u64{u32(__builtin_ctz(bytes)) + 1} << 56));
}

// Two registers of 32 bits as they lie in memory, the first one first.
static Value *joined(frame &f, Value *first, Value *second) {
    llvm::Type *i64 = f.ir.getInt64Ty();
    return f.ir.CreateOr(f.ir.CreateZExt(first, i64), f.ir.CreateShl(f.ir.CreateZExt(second, i64), 32));
}

static std::pair<Value *, Value *> parted(frame &f, Value *both) {
    llvm::Type *i32 = f.ir.getInt32Ty();
    return {f.ir.CreateTrunc(both, i32), f.ir.CreateTrunc(f.ir.CreateLShr(both, 32), i32)};
}

static Value *joined_whole(frame &f, Value *first, Value *second) {
    Value *none = llvm::PoisonValue::get(llvm::FixedVectorType::get(f.ir.getInt64Ty(), 2));
    return f.insert(f.insert(none, first, 0), second, 1);
}

static u32 second_of(u32 r) { return r == 30 ? u32{zero} : r + 1; }             // casp's pairs; r is even

static outcome compare_and_swap(frame &f, const insn &i) {
    Value *at = f.x(i.rn);
    if (i.op == op_cas) {
        Value *old = f.atomic(at, update::compare, f.x(i.rd, i.bits), f.x(i.rm, i.bits), i.order);
        f.set_x(i.rm, f.ir.CreateZExtOrTrunc(old, f.ir.getIntNTy(i.size)));
        return outcome::translated;
    }
    if (i.size == 32) {
        Value *old = f.atomic(at, update::compare, joined(f, f.x(i.rd, 32), f.x(second_of(i.rd), 32)), joined(f, f.x(i.rm, 32), f.x(second_of(i.rm), 32)), i.order);
        auto [first, second] = parted(f, old);
        f.set_x(i.rm, first);
        f.set_x(second_of(i.rm), second);
        return outcome::translated;
    }
    // Across 16 bytes a processor may do it or raise this (ARM B2.8.2.1.2), as the presented one does.
    f.trap_if(f.ir.CreateNot(f.test_aligned(at, 16)), trap::alignment);
    Value *old = f.compare_two(at, joined_whole(f, f.x(i.rd), f.x(second_of(i.rd))), joined_whole(f, f.x(i.rm), f.x(second_of(i.rm))), i.order);
    f.set_x(i.rm, f.extract(old, 0));
    f.set_x(second_of(i.rm), f.extract(old, 1));
    return outcome::translated;
}

static outcome read_and_change(frame &f, const insn &i) {
    update how;
    Value *v = f.x(i.rm, i.bits);
    switch (i.op) {
    case op_swp: how = update::put; break;
    case op_ldadd: how = update::add; break;
    case op_ldclr: how = update::bit_and; v = f.ir.CreateNot(v); break;
    case op_ldset: how = update::bit_or; break;
    case op_ldeor: how = update::bit_xor; break;
    case op_ldsmax: how = update::signed_max; break;
    case op_ldsmin: how = update::signed_min; break;
    case op_ldumax: how = update::unsigned_max; break;
    case op_ldumin: how = update::unsigned_min; break;
    default: return outcome::not_translated;
    }
    Value *old = f.atomic(f.x(i.rn), how, v, nullptr, i.order);
    f.set_x(i.rd, f.ir.CreateZExtOrTrunc(old, f.ir.getIntNTy(i.size)));
    return outcome::translated;
}

// Exclusive accesses are POWER8's own, larx and stcx.: the reservation is lost by any other processor's store, as the mark is, and
// not by reading the same number again, which a comparison would take for "nothing happened". What stcx. does at another address or
// with another size than larx is undefined, so state::exclusive has both. An address that is no multiple of the size, which the
// presented processor takes inside 16 bytes, raises the alignment exception, as every processor before Armv8.4 does.

static const char *size_letter(u32 bytes) { return bytes == 1 ? "b" : bytes == 2 ? "h" : bytes == 4 ? "w" : bytes == 8 ? "d" : "q"; }

static outcome load_exclusive(frame &f, const insn &i) {
    const bool two = i.op == op_load_exclusive_pair;
    const u32 bytes = i.bits / 8 * (two ? 2 : 1);
    Value *at = f.x(i.rn);
    llvm::Type *i64 = f.ir.getInt64Ty();
    if (bytes > 1)
        f.trap_if(f.ir.CreateNot(f.test_aligned(at, bytes)), trap::alignment);
    f.before(i.order, true);
    Value *first, *second = nullptr;
    if (bytes == 16) {                                   // the even register has what lies first in memory on a big host
        Value *all = f.access("1:\tlqarx 8,0,$2", "=&{r8},=&{r9},r", "", llvm::StructType::get(i64, i64), {at}, 1, effect::load);
        first = f.reversed(f.ir.CreateExtractValue(all, f.opt.little ? 1 : 0));
        second = f.reversed(f.ir.CreateExtractValue(all, f.opt.little ? 0 : 1));
    } else {
        Value *v = f.access(std::string("1:\tl") + size_letter(bytes) + "arx $0,0,$1", "=r,r", "", i64, {at}, 1, effect::load);
        v = f.reversed(f.ir.CreateTrunc(v, f.ir.getIntNTy(8 * bytes)));
        if (two)
            std::tie(first, second) = parted(f, v);
        else
            first = f.ir.CreateZExtOrTrunc(v, f.ir.getIntNTy(i.size));
    }
    f.after(i.order);
    f.set_x(i.rd, first);
    if (two)
        f.set_x(i.ra, second);
    f.set_exclusive(f.exclusive_key(at, bytes));
    return outcome::translated;
}

static outcome store_exclusive(frame &f, const insn &i) {
    const bool two = i.op == op_store_exclusive_pair;
    const u32 bytes = i.bits / 8 * (two ? 2 : 1);
    Value *at = f.x(i.rn), *a = f.x(i.rd, i.bits), *b = two ? f.x(i.ra, i.bits) : nullptr;
    llvm::Type *i64 = f.ir.getInt64Ty();
    if (bytes > 1)
        f.trap_if(f.ir.CreateNot(f.test_aligned(at, bytes)), trap::alignment);
    llvm::BasicBlock *here = f.ir.GetInsertBlock(), *marked = f.new_block(), *done = f.new_block();
    f.ir.CreateCondBr(f.ir.CreateICmpEQ(f.exclusive(), f.exclusive_key(at, bytes)), marked, done);
    f.ir.SetInsertPoint(marked);
    f.before(i.order, false);
    Value *failed;                                       // 0 when it was stored, from CR0's EQ
    const std::string status = "\n\tmfocrf $0,128\n\trlwinm $0,$0,3,31,31\n\txori $0,$0,1";
    if (bytes == 16) {
        Value *low = f.reversed(a), *high = f.reversed(b);
        failed = f.access("1:\tstqcx. 8,0,$3" + status, "=&r,{r8},{r9},r", "~{cr0}", i64, {f.opt.little ? high : low, f.opt.little ? low : high, at}, 1, effect::store);
    } else {
        Value *v = f.reversed(two ? joined(f, a, b) : a);
        failed = f.access(std::string("1:\tst") + size_letter(bytes) + "cx. $1,0,$2" + status, "=&r,r,r", "~{cr0}", i64, {f.ir.CreateZExt(v, i64), at}, 1, effect::store);
    }
    llvm::BasicBlock *end = f.ir.GetInsertBlock();
    f.ir.CreateBr(done);
    f.ir.SetInsertPoint(done);
    llvm::PHINode *result = f.ir.CreatePHI(i64, 2);
    result->addIncoming(f.number(64, 1), here);
    result->addIncoming(failed, end);
    f.set_exclusive(f.number(64, 0));
    f.set_x(i.rm, result);
    return outcome::translated;
}

outcome lift_atomics(frame &f, const insn &i) {
    switch (i.op) {
    case op_cas:
    case op_casp: return compare_and_swap(f, i);
    case op_load_exclusive:
    case op_load_exclusive_pair: return load_exclusive(f, i);
    case op_store_exclusive:
    case op_store_exclusive_pair: return store_exclusive(f, i);
    case op_load: {
        Value *moved, *at = f.address(i, &moved);
        f.before(i.order, true);
        Value *v = f.guest_load(at, i.bits);
        f.after(i.order);
        f.set_x(i.rd, i.sign ? f.ir.CreateSExt(v, f.ir.getIntNTy(i.size)) : f.ir.CreateZExtOrTrunc(v, f.ir.getIntNTy(i.size)));
        return outcome::translated;
    }
    case op_store: {
        Value *moved, *at = f.address(i, &moved), *v = f.x(i.rd, i.bits);
        f.before(i.order, false);
        f.guest_store(at, v);
        return outcome::translated;
    }
    default: return read_and_change(f, i);
    }
}

}  // namespace p18::arm64
