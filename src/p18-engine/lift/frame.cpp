// The frame of x86-64 code: its registers and flags as slots of a region (region.h), its operands, conditions and exceptions, and
// the barriers that keep its order.
#include "lift.h"

#include "chain.h"
#include "routines/sse_fp.h"

#include <llvm/IR/CFG.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/Support/ErrorHandling.h>

namespace p18 {

using llvm::Value;

using lift_function = outcome (*)(frame &, const insn &);
static const lift_function lifts[] = {
#define FAMILY(name) lift_##name,
#include "families.inc"
#undef FAMILY
};

// slots and the state block

u64 frame::slot_offset(u32 n) const {
    if (n >= slot_xmm)
        return offsetof(state, xmm) + 16 * (n - slot_xmm);
    if (n >= slot_flags)
        return offsetof(state, flag_kind) + 8 * (n - slot_flags);
    return offsetof(state, gpr) + 8 * n;
}
static_assert(offsetof(state, other_flags) == offsetof(state, flag_kind) + 4 * 8);

void frame::make_slots() {
    slot.resize(slots);
    for (u32 n = 0; n < slots; n++)
        if (n < slot_flags + 5 || n >= slot_xmm)
            slot[n] = ir.CreateAlloca(n < slot_xmm ? ir.getInt64Ty() : xmm_type);
    for (llvm::AllocaInst *&f : one_flag)
        f = ir.CreateAlloca(ir.getInt1Ty());
    for (llvm::AllocaInst **f : {&less, &less_equal, &below_equal, &ordinary})
        *f = ir.CreateAlloca(ir.getInt1Ty());
    of_flags.assign(one_flag, one_flag + 6);
    of_flags.insert(of_flags.end(), {less, less_equal, below_equal});
}

void frame::fill() {
    slots_from_state();
    Value *word[4];
    for (u32 n = 0; n < 4; n++)
        word[n] = ir.CreateLoad(ir.getInt64Ty(), slot[slot_flags + n]);
    spread_flags(call("p18_flags", ir.getInt64Ty(), word));
    look_at_mode();
    reload();
}

void frame::look_at_mode() {
    Value *mode = ir.CreateAnd(field(offsetof(state, mxcsr), ir.getInt64Ty()), number(64, mxcsr_mode));
    ir.CreateStore(ir.CreateICmpEQ(mode, number(64, mxcsr_ordinary)), ordinary);
}

outcome frame::lift_one(const insn &i) {
    if (opt.first && opt.first(*this, i) == outcome::translated)
        return outcome::translated;
    return opt.lifted >> i.family & 1 ? lifts[i.family](*this, i) : outcome::not_translated;
}

frame::frame(llvm::Module &m, const options &o, const std::string &name, const code &c, u64 entry)
    : region_frame(m, o, {slot_flags, slot_xmm, offsetof(state, rip)}, name, c), opt(o) {
    make(entry);
}

void frame::read_instruction(u64 at) {
    decode(source.bytes + (at - source.address), u32(source.length - (at - source.address)), opt.guest, &instruction);
    next = at + instruction.length;
    address_bits = instruction.address_size;
}

bool frame::lift_instruction(u32 *family) {
    const insn i = instruction;
    if (i.exception == invalid_opcode || i.exception == general_protection) {
        trap(i.exception == invalid_opcode ? 6 : 13);
        return true;
    }
    *family = i.exception == none ? u32{i.family} : u32{families};
    return i.exception == none && (chain::lift(*this, i) || lift_one(i) == outcome::translated);
}

bool frame::before(u64 at, u64 *from, insn *i) const {
    auto found = came_from.find(at);
    if (found == came_from.end())
        return false;
    *from = found->second;
    decode(guest_bytes(*from, 1), u32(source.length - (*from - source.address)), opt.guest, i);
    return true;
}

// operands

Value *frame::gpr(u32 n, u32 bits, bool high) {
    Value *v = ir.CreateLoad(ir.getInt64Ty(), slot[n]);
    return ir.CreateTrunc(high ? ir.CreateLShr(v, 8) : v, ir.getIntNTy(bits));
}

void frame::set_gpr(u32 n, Value *v, bool high) {
    u32 bits = v->getType()->getIntegerBitWidth();
    if (bits < 32) {
        u64 mask = ((u64{1} << bits) - 1) << (high ? 8 : 0);
        Value *part = ir.CreateZExt(v, ir.getInt64Ty());
        v = ir.CreateOr(ir.CreateAnd(gpr(n), ir.getInt64(~mask)), high ? ir.CreateShl(part, 8) : part);
    }
    ir.CreateStore(ir.CreateZExt(v, ir.getInt64Ty()), slot[n]);
}

Value *frame::read(const operand &o) {
    if (o.kind == p18::gpr)
        return gpr(o.reg, o.size, o.high);
    if (o.kind == immediate)
        return number(o.size, u64(o.value));
    if (o.kind == memory)
        return guest_load(address(o), o.size);
    llvm::report_fatal_error("read: an operand that is no number");
}

Value *frame::read(const operand &o, u32 bits) {
    return o.kind == immediate ? number(bits, u64(o.value)) : ir.CreateSExtOrTrunc(read(o), ir.getIntNTy(bits));
}

void frame::write(const operand &o, Value *v) {
    if (o.kind == p18::gpr)
        set_gpr(o.reg, v, o.high);
    else if (o.kind == memory)
        guest_store(address(o), v);
    else
        llvm::report_fatal_error("write: an operand that is no place");
}

Value *frame::offset(const operand &o, s64 sp_moved) {
    u64 plain = u64(o.value) + (o.reg == base_rip ? next : 0) + (o.reg == 4 ? u64(sp_moved) : 0);
    Value *at = number(64, plain);
    if (o.index != no_register)
        at = ir.CreateAdd(ir.CreateMul(gpr(o.index), number(64, o.scale)), at);
    if (o.reg < base_rip)
        at = ir.CreateAdd(gpr(o.reg), at);
    return address_bits == 64 ? at : ir.CreateAnd(at, ir.getInt64((u64{1} << address_bits) - 1));
}

Value *frame::address(const operand &o, s64 sp_moved) {
    Value *at = offset(o, sp_moved);
    if (o.segment == seg_fs || o.segment == seg_gs)
        at = ir.CreateAdd(at, field(o.segment == seg_fs ? offsetof(state, fs_base) : offsetof(state, gs_base), ir.getInt64Ty()));
    return opt.guest == mode_32 ? ir.CreateAnd(at, ir.getInt64(0xFFFFFFFF)) : at;
}

Value *frame::sp() { return opt.guest == mode_32 ? ir.CreateZExt(gpr(4, 32), ir.getInt64Ty()) : gpr(4); }
void frame::set_sp(Value *v) { set_gpr(4, v); }
Value *frame::moved_sp(Value *sp, s64 by) {
    Value *v = ir.CreateAdd(sp, number(64, u64(by)));
    return opt.guest == mode_32 ? ir.CreateAnd(v, ir.getInt64(0xFFFFFFFF)) : v;
}

Value *frame::xmm(u32 n) {
    return current && current->quick ? current->xmm(n) : ir.CreateLoad(xmm_type, slot[slot_xmm + n]);
}
void frame::set_xmm(u32 n, Value *v) {
    if (current && current->quick)
        current->set_xmm(n, v);
    else
        ir.CreateStore(as_xmm(v), slot[slot_xmm + n]);
}

// flags

static u32 place(flag f) {
    static const u32 places[] = {at_cf, at_pf, at_af, at_zf, at_sf, at_of};
    return places[u32(f)];
}

Value *frame::read_flag(flag which) { return ir.CreateLoad(ir.getInt1Ty(), one_flag[u32(which)]); }

Value *frame::condition(u32 n) {
    llvm::AllocaInst *of[] = {one_flag[u32(flag::of)], one_flag[u32(flag::cf)], one_flag[u32(flag::zf)], below_equal,
                              one_flag[u32(flag::sf)], one_flag[u32(flag::pf)], less, less_equal};
    Value *v = ir.CreateLoad(ir.getInt1Ty(), of[n >> 1]);
    return n & 1 ? ir.CreateNot(v) : v;
}

void frame::derive_flags() {
    Value *l = ir.CreateXor(read_flag(flag::sf), read_flag(flag::of)), *z = read_flag(flag::zf);
    ir.CreateStore(l, less);
    ir.CreateStore(ir.CreateOr(l, z), less_equal);
    ir.CreateStore(ir.CreateOr(read_flag(flag::cf), z), below_equal);
}

void frame::spread_flags(Value *word) {
    for (u32 f = 0; f < 6; f++)
        ir.CreateStore(ir.CreateTrunc(ir.CreateLShr(word, place(flag(f))), ir.getInt1Ty()), one_flag[f]);
    derive_flags();
}

void frame::set_record(u64 kind, u32 bits, Value *result, Value *operand, Value *word) {
    ir.CreateStore(number(64, kind | u64{bits} << 8), slot[slot_flags]);
    if (result)
        ir.CreateStore(wide(result), slot[slot_flags + 1]);
    if (operand)
        ir.CreateStore(wide(operand), slot[slot_flags + 2]);
    ir.CreateStore(word, slot[slot_flags + 3]);
}

void frame::set_flags_result(Value *result, Value *cf, Value *af, Value *of) {
    Value *zero = llvm::ConstantInt::get(result->getType(), 0);
    Value *ones = ir.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, ir.CreateTrunc(result, ir.getInt8Ty()));
    ir.CreateStore(ir.CreateICmpEQ(result, zero), one_flag[u32(flag::zf)]);
    ir.CreateStore(ir.CreateICmpSLT(result, zero), one_flag[u32(flag::sf)]);
    ir.CreateStore(ir.CreateNot(ir.CreateTrunc(ones, ir.getInt1Ty())), one_flag[u32(flag::pf)]);
    Value *word = number(64, 0);
    for (auto [f, v] : {std::pair{flag::cf, cf}, {flag::af, af}, {flag::of, of}}) {
        if (v)
            ir.CreateStore(v, one_flag[u32(f)]);
        word = ir.CreateOr(word, ir.CreateShl(ir.CreateZExt(read_flag(f), ir.getInt64Ty()), place(f)));
    }
    derive_flags();
    set_record(flags_result, result->getType()->getIntegerBitWidth(), result, nullptr, word);
}

void frame::set_flags_logic(Value *result) {
    set_flags_result(result, ir.getFalse(), ir.getFalse(), ir.getFalse());
}

static Value *bit_4(llvm::IRBuilder<> &ir, Value *a, Value *b, Value *result) {
    return ir.CreateTrunc(ir.CreateLShr(ir.CreateXor(ir.CreateXor(a, b), result), 4), ir.getInt1Ty());
}

void frame::set_flags_add(Value *a, Value *b, Value *result, Value *carry) {
    Value *zero = llvm::ConstantInt::get(result->getType(), 0);
    Value *cf = ir.CreateICmpULT(result, b);
    if (carry)
        cf = ir.CreateOr(cf, ir.CreateAnd(carry, ir.CreateICmpEQ(result, b)));
    Value *of = ir.CreateICmpSLT(ir.CreateAnd(ir.CreateXor(a, result), ir.CreateXor(b, result)), zero);
    set_flags_result(result, cf, bit_4(ir, a, b, result), of);
    set_record(flags_add, result->getType()->getIntegerBitWidth(), result, b, carry ? ir.CreateZExt(carry, ir.getInt64Ty()) : number(64, 0));
}

void frame::set_flags_sub(Value *a, Value *b, Value *result, Value *borrow) {
    Value *zero = llvm::ConstantInt::get(result->getType(), 0);
    Value *cf = ir.CreateICmpULT(a, b);
    if (borrow)
        cf = ir.CreateOr(cf, ir.CreateAnd(borrow, ir.CreateICmpEQ(a, b)));
    Value *of = ir.CreateICmpSLT(ir.CreateAnd(ir.CreateXor(a, b), ir.CreateXor(a, result)), zero);
    set_flags_result(result, cf, bit_4(ir, a, b, result), of);
    if (!borrow) {                                       // one compare each, for the conditions of cmp and sub
        ir.CreateStore(ir.CreateICmpEQ(a, b), one_flag[u32(flag::zf)]);
        ir.CreateStore(ir.CreateICmpSLT(a, b), less);
        ir.CreateStore(ir.CreateICmpSLE(a, b), less_equal);
        ir.CreateStore(ir.CreateICmpULE(a, b), below_equal);
    }
    set_record(flags_sub, result->getType()->getIntegerBitWidth(), result, b, borrow ? ir.CreateZExt(borrow, ir.getInt64Ty()) : number(64, 0));
}

Value *frame::eflags() {
    Value *word = ir.CreateLoad(ir.getInt64Ty(), slot[slot_flags + 4]);
    for (u32 f = 0; f < 6; f++)
        word = ir.CreateOr(word, ir.CreateShl(ir.CreateZExt(read_flag(flag(f)), ir.getInt64Ty()), place(flag(f))));
    return word;
}

void frame::set_eflags(Value *v, u64 mask) {
    Value *word = ir.CreateOr(ir.CreateAnd(eflags(), number(64, ~mask)), ir.CreateAnd(v, number(64, mask)));
    if (mask & six_flags) {
        spread_flags(word);
        set_record(flags_plain, 0, nullptr, nullptr, ir.CreateAnd(word, number(64, six_flags)));
    }
    if (mask & ~six_flags)
        ir.CreateStore(ir.CreateAnd(word, number(64, ~six_flags)), slot[slot_flags + 4]);
}

void frame::set_flag(flag which, Value *v) {
    set_eflags(ir.CreateShl(ir.CreateZExt(v, ir.getInt64Ty()), place(which)), u64{1} << place(which));
}

// control

void frame::call_region(Value *target, Value *sp) {
    // with its return address still on the stack the called code has jumped
    region_frame::call_region(target, [&](Value *) { return ir.CreateICmpULT(field(slot_offset(4), ir.getInt64Ty()), sp); });
}

void frame::trap(u32 vector, u64 error, bool after) {
    llvm::FunctionType *type = llvm::FunctionType::get(ir.getInt64Ty(), {ir.getPtrTy(), ir.getInt64Ty(), ir.getInt64Ty()}, false);
    set_field(offsetof(state, rip), number(64, after ? next : pc));
    boundary();
    ir.CreateRet(ir.CreateCall(module.getOrInsertFunction("p18_trap", type), {block_of_state, number(64, vector), number(64, error)}));
    ended = true;
}

void frame::trap_if(Value *when, u32 vector, u64 error) {
    llvm::BasicBlock *bad = new_block(), *good = new_block();
    ir.CreateCondBr(when, bad, good);
    ir.SetInsertPoint(bad);
    trap(vector, error);
    ended = false;
    ir.SetInsertPoint(good);
}

// x86 lets only a load pass an earlier store. lwsync keeps all other pairs in order (ISA p. 817, 818); it is put before
// an access when an earlier one that has to stay before it has none behind it yet. What was before a region, and what a
// routine or another region did, may have ended with a load. Nothing is needed where the pages keep the order themselves
// (SAO, ISA p. 772).
void frame::put_barriers() {
    if (opt.order == order::sao)
        return;
    enum : u32 { stores = 1, loads = 2, loads_no_sync = 4, all = 7 };      // accesses with no barrier, and with no sync, behind them
    std::map<const llvm::Instruction *, pending_access *> access_of;
    for (pending_access &a : accesses)
        access_of[a.call] = &a;
    // the state after an instruction; `barrier` becomes what has to stand before it
    auto step = [&](const llvm::Instruction &i, u32 open, const char *&barrier) -> u32 {
        const auto *c = llvm::dyn_cast<llvm::CallInst>(&i);
        if (!c || c->getCalledOperand() == boundary_mark.getCallee() || c->getCalledOperand() == reload_mark.getCallee() ||
            c->getCalledOperand() == settle_mark.getCallee())
            return open;
        auto access = access_of.find(c);
        auto known = effects.find(c);
        if (access == access_of.end() && known == effects.end())
            return c->doesNotAccessMemory() || llvm::isa<llvm::IntrinsicInst>(c) ? open : u32{all};
        effect what = access != access_of.end() ? access->second->what : known->second;
        if (what == effect::fence)
            return 0;
        if (what != effect::store && opt.order == order::barrier_strict && open & loads_no_sync) {
            barrier = "sync\n";
            open = 0;
        } else if (open & loads || (open & stores && what != effect::load)) {
            barrier = "lwsync\n";
            open &= loads_no_sync;
        }
        return open | (what == effect::store ? u32{stores} : what == effect::load ? loads | loads_no_sync : u32{all});
    };
    std::map<const llvm::BasicBlock *, u32> at_start{{&function->getEntryBlock(), all}};
    const char *barrier = nullptr;
    for (bool again = true; again;) {
        again = false;
        for (llvm::BasicBlock &b : *function) {
            u32 open = at_start[&b];
            for (const llvm::Instruction &i : b)
                open = step(i, open, barrier);
            for (const llvm::BasicBlock *s : llvm::successors(&b))
                if (u32 joined = at_start[s] | open; joined != at_start[s])
                    at_start[s] = joined, again = true;
        }
    }
    for (llvm::BasicBlock &b : *function) {
        u32 open = at_start[&b];
        for (const llvm::Instruction &i : b) {
            barrier = nullptr;
            open = step(i, open, barrier);
            if (barrier)
                access_of.at(&i)->text.insert(0, barrier);
        }
    }
}

}  // namespace p18
