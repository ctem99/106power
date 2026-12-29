// The frame of arm64 code: its registers and flags as slots of a region (../lift/region.h), its operands, addresses, conditions,
// atomic instructions, calls and exceptions. "ARM" is the Arm Architecture Reference Manual, DDI 0487 N.a.a, by section.
#include "frame.h"

namespace p18::arm64 {

using llvm::Value;

using lift_function = outcome (*)(frame &, const insn &);
static const lift_function lifts[families] = {lift_integer, lift_branches, lift_loads, lift_atomics, lift_system, lift_structures, lift_floats, lift_vectors};
static_assert(family_integer == 0 && family_branches == 1 && family_loads == 2 && family_atomics == 3 && family_system == 4 && family_structures == 5 &&
              family_floats == 6 && family_vectors == 7);

// slots and the state block

u64 frame::slot_offset(u32 n) const {
    if (n >= slot_v)
        return offsetof(state, v) + 16 * (n - slot_v);
    if (n == slot_exclusive)
        return offsetof(state, exclusive);
    if (n >= slot_flags)
        return offsetof(state, flag_kind) + 8 * (n - slot_flags);
    return offsetof(state, x) + 8 * n;
}

void frame::make_slots() {
    slot.resize(slots);
    for (u32 n = 0; n < slots; n++)
        if (n <= slot_exclusive || n >= slot_v)
            slot[n] = ir.CreateAlloca(n < slot_v ? ir.getInt64Ty() : xmm_type);
    for (llvm::AllocaInst *&f : one_flag)
        f = ir.CreateAlloca(ir.getInt1Ty());
    ordinary = ir.CreateAlloca(ir.getInt1Ty());
    for (llvm::AllocaInst **f : {&less, &less_equal, &higher})
        *f = ir.CreateAlloca(ir.getInt1Ty());
    of_flags.assign(one_flag, one_flag + 4);
    of_flags.insert(of_flags.end(), {less, less_equal, higher});
}

void frame::fill() {
    slots_from_state();
    Value *word[4];
    for (u32 n = 0; n < 4; n++)
        word[n] = ir.CreateLoad(ir.getInt64Ty(), slot[slot_flags + n]);
    Value *flags = call("p18_arm64_flags", ir.getInt64Ty(), word);
    for (u32 f = 0; f < 4; f++)
        ir.CreateStore(ir.CreateTrunc(ir.CreateLShr(flags, at_v + f), ir.getInt1Ty()), one_flag[f]);
    derive_flags();
    look_at_mode();
    reload();
}

void frame::look_at_mode() {
    ir.CreateStore(ir.CreateICmpEQ(ir.CreateAnd(field(offsetof(state, fpcr), ir.getInt64Ty()), number(64, fpcr_unusual)), number(64, 0)), ordinary);
}

frame::frame(llvm::Module &m, const options &o, const std::string &name, const code &c, u64 entry)
    : region_frame(m, o, {slot_flags, slot_v, offsetof(state, pc)}, name, c), opt(o) {
    make(entry);
}

static u32 word_at(const u8 *b) { return b[0] | b[1] << 8 | b[2] << 16 | u32{b[3]} << 24; }

void frame::read_instruction(u64 at) {
    next = at + 4;
    const u8 *bytes = at & 3 ? nullptr : guest_bytes(at, 4);
    decode(bytes ? word_at(bytes) : 0, &instruction);     // 0 is udf
}

bool frame::lift_instruction(u32 *family) {
    const insn i = instruction;
    if (i.exception != none) {
        trap(arm64::trap::undefined);
        return true;
    }
    *family = i.family;
    if (!(opt.lifted >> i.family & 1) || !lifts[i.family])
        return false;
    if (blocks.count(pc))                                // several ways may lead here
        facts = {};
    if (by_mode(i) && !opt.only_search) {
        run();
        return true;
    }
    return lift_one(i);
}

bool frame::lift_one(const insn &i) {
    if (opt.first && !careful)
        opt.first(*this, i);
    return lifts[i.family](*this, i) == outcome::translated;
}

bool frame::before(u64 at, u64 *from, insn *i) const {
    auto found = came_from.find(at);
    if (found == came_from.end())
        return false;
    *from = found->second;
    decode(word_at(guest_bytes(*from, 4)), i);
    return true;
}

// operands

Value *frame::x(u32 n, u32 bits) {
    if (n == zero)
        return number(bits, 0);
    return ir.CreateTrunc(ir.CreateLoad(ir.getInt64Ty(), slot[n]), ir.getIntNTy(bits));
}

void frame::set_x(u32 n, Value *v) {
    if (n != zero)
        ir.CreateStore(ir.CreateZExt(v, ir.getInt64Ty()), slot[n]);
}

Value *frame::extended(Value *v, u32 how, u32 bits) {
    const u32 from = std::min(8u << (how & 3), v->getType()->getIntegerBitWidth());
    Value *part = ir.CreateTrunc(v, ir.getIntNTy(from));
    return how & 4 ? ir.CreateSExtOrTrunc(part, ir.getIntNTy(bits)) : ir.CreateZExtOrTrunc(part, ir.getIntNTy(bits));
}

Value *frame::second(const insn &i) {
    if (i.layout == layout_addsub_imm || i.layout == layout_log_imm || i.layout == layout_condcmp_imm)
        return number(i.size, u64(i.value));
    if (i.extend != no_extension)
        return ir.CreateShl(extended(x(i.rm, i.size), i.extend, i.size), i.amount);
    Value *v = x(i.rm, i.size);
    if (!i.amount)
        return v;
    switch (i.shift) {
    case shift_lsl: return ir.CreateShl(v, i.amount);
    case shift_lsr: return ir.CreateLShr(v, i.amount);
    case shift_asr: return ir.CreateAShr(v, i.amount);
    default: return ir.CreateIntrinsic(llvm::Intrinsic::fshr, {v->getType()}, {v, v, number(i.size, i.amount)});
    }
}

Value *frame::address(const insn &i, Value **written) {
    *written = nullptr;
    if (i.layout == layout_loadlit)
        return number(64, pc + u64(i.value));
    Value *base = x(i.rn);
    if (i.layout == layout_ldst_regoff)
        return ir.CreateAdd(base, ir.CreateShl(extended(x(i.rm), i.extend, 64), i.amount));
    Value *moved = ir.CreateAdd(base, number(64, u64(i.value)));
    if (i.index != index_offset)
        *written = moved;
    return i.index == index_post ? base : moved;
}

// The signature lies in bits 54 to 48 and is replaced by bit 55, which tells the lower half of the addresses from the upper; the top
// byte is the program's own in the lower half and part of the signature in the upper (ARM D8.10, with 48 bits of address and the top
// byte ignored for programs only: arm64 Linux). Darwin's, with 47 bits and for code the top byte too, belongs to the reader of its
// programs.
Value *frame::without_signature(Value *v) {
    Value *upper = ir.CreateICmpNE(ir.CreateAnd(v, number(64, u64{1} << 55)), number(64, 0));
    return ir.CreateSelect(upper, ir.CreateOr(v, number(64, 0xFFFFull << 48)), ir.CreateAnd(v, number(64, ~(0x7Full << 48))));
}

// flags

Value *frame::condition(u32 n) {
    if (n >= 14)
        return ir.getTrue();
    llvm::AllocaInst *of[] = {one_flag[u32(flag::z)], one_flag[u32(flag::c)], one_flag[u32(flag::n)], one_flag[u32(flag::v)], higher, less, less_equal};
    Value *v = ir.CreateLoad(ir.getInt1Ty(), of[n >> 1]);
    return (n & 1) != (n >= 10) ? ir.CreateNot(v) : v;   // ge and gt are those without less and less_equal
}

void frame::derive_flags() {
    Value *l = ir.CreateXor(read_flag(flag::n), read_flag(flag::v)), *z = read_flag(flag::z);
    ir.CreateStore(l, less);
    ir.CreateStore(ir.CreateOr(l, z), less_equal);
    ir.CreateStore(ir.CreateAnd(read_flag(flag::c), ir.CreateNot(z)), higher);
}

void frame::write_flags(Value *n, Value *z, Value *c, Value *v) {
    ir.CreateStore(n, one_flag[u32(flag::n)]);
    ir.CreateStore(z, one_flag[u32(flag::z)]);
    ir.CreateStore(c, one_flag[u32(flag::c)]);
    ir.CreateStore(v, one_flag[u32(flag::v)]);
    derive_flags();
}

void frame::set_record(u64 kind, u32 bits, Value *result, Value *operand, Value *word) {
    ir.CreateStore(number(64, kind | u64{bits} << 8), slot[slot_flags]);
    if (result)
        ir.CreateStore(wide(result), slot[slot_flags + 1]);
    if (operand)
        ir.CreateStore(wide(operand), slot[slot_flags + 2]);
    if (word)
        ir.CreateStore(word, slot[slot_flags + 3]);
}

static Value *negative(llvm::IRBuilder<> &ir, Value *v) { return ir.CreateICmpSLT(v, llvm::ConstantInt::get(v->getType(), 0)); }

void frame::set_flags_logic(Value *result) {
    Value *zero = llvm::ConstantInt::get(result->getType(), 0);
    write_flags(ir.CreateICmpSLT(result, zero), ir.CreateICmpEQ(result, zero), ir.getFalse(), ir.getFalse());
    ir.CreateStore(ir.CreateICmpSLE(result, zero), less_equal);
    set_record(flags_result, result->getType()->getIntegerBitWidth(), result, nullptr, nullptr);
}

void frame::set_flags_add(Value *a, Value *b, Value *result, Value *carry) {
    Value *c = ir.CreateICmpULT(result, b);
    if (carry)
        c = ir.CreateOr(c, ir.CreateAnd(carry, ir.CreateICmpEQ(result, b)));
    write_flags(negative(ir, result), ir.CreateICmpEQ(result, llvm::ConstantInt::get(result->getType(), 0)), c,
                negative(ir, ir.CreateAnd(ir.CreateXor(a, result), ir.CreateXor(b, result))));
    set_record(flags_add, result->getType()->getIntegerBitWidth(), result, b, carry ? ir.CreateZExt(carry, ir.getInt64Ty()) : number(64, 0));
}

void frame::set_flags_sub(Value *a, Value *b, Value *result, Value *borrow) {
    Value *c = ir.CreateICmpUGE(a, b);
    if (borrow)
        c = ir.CreateSelect(borrow, ir.CreateICmpUGT(a, b), c);
    write_flags(negative(ir, result), borrow ? ir.CreateICmpEQ(result, llvm::ConstantInt::get(result->getType(), 0)) : ir.CreateICmpEQ(a, b), c,
                negative(ir, ir.CreateAnd(ir.CreateXor(a, b), ir.CreateXor(a, result))));
    if (!borrow) {                                       // one compare each, for the conditions of cmp
        ir.CreateStore(ir.CreateICmpSLT(a, b), less);
        ir.CreateStore(ir.CreateICmpSLE(a, b), less_equal);
        ir.CreateStore(ir.CreateICmpUGT(a, b), higher);
    }
    set_record(flags_sub, result->getType()->getIntegerBitWidth(), result, b, borrow ? ir.CreateZExt(borrow, ir.getInt64Ty()) : number(64, 0));
}

// N, Z, C and V are less, equal, not less and unordered (ARM, shared pseudocode function FPCompare).
void frame::set_flags_floats(llvm::CallInst *cr, Value *a, Value *b, u32 bits) {
    Value *lt = ir.CreateExtractValue(cr, 0), *gt = ir.CreateExtractValue(cr, 1), *eq = ir.CreateExtractValue(cr, 2), *none = ir.CreateExtractValue(cr, 3);
    ir.CreateStore(lt, one_flag[u32(flag::n)]);
    ir.CreateStore(eq, one_flag[u32(flag::z)]);
    ir.CreateStore(ir.CreateNot(lt), one_flag[u32(flag::c)]);
    ir.CreateStore(none, one_flag[u32(flag::v)]);
    ir.CreateStore(ir.CreateNot(ir.CreateOr(gt, eq)), less);
    ir.CreateStore(ir.CreateNot(gt), less_equal);
    ir.CreateStore(ir.CreateNot(ir.CreateOr(lt, eq)), higher);
    set_record(flags_floats, bits, a, b, nullptr);
}

Value *frame::flag_word() {
    Value *word = number(64, 0);
    for (u32 f = 0; f < 4; f++)
        word = ir.CreateOr(word, ir.CreateShl(ir.CreateZExt(read_flag(flag(f)), ir.getInt64Ty()), at_v + f));
    return word;
}

Value *frame::nzcv() { return flag_word(); }

void frame::set_nzcv(Value *word) {
    Value *f[4];
    for (u32 n = 0; n < 4; n++)
        f[n] = ir.CreateTrunc(ir.CreateLShr(word, at_v + n), ir.getInt1Ty());
    write_flags(f[3], f[2], f[1], f[0]);
    set_record(flags_plain, 0, nullptr, nullptr, ir.CreateAnd(word, number(64, 15ull << at_v)));
}

void frame::set_flags_if(Value *when, Value *a, Value *b, bool add, u32 other) {
    Value *result = add ? ir.CreateAdd(a, b) : ir.CreateSub(a, b);
    if (add)
        set_flags_add(a, b, result);
    else
        set_flags_sub(a, b, result);
    const bool n = other & 8, z = other & 4, c = other & 2, v = other & 1;
    const std::pair<llvm::AllocaInst *, bool> all[] = {{one_flag[u32(flag::n)], n}, {one_flag[u32(flag::z)], z}, {one_flag[u32(flag::c)], c},
                                                        {one_flag[u32(flag::v)], v}, {less, n != v}, {less_equal, z || n != v}, {higher, c && !z}};
    for (auto [at, plain] : all)
        ir.CreateStore(ir.CreateSelect(when, ir.CreateLoad(ir.getInt1Ty(), at), ir.getInt1(plain)), at);
    set_record(flags_plain, 0, nullptr, nullptr, flag_word());
}

// vector registers

Value *frame::lowest(Value *v) {
    const u32 bits = v->getType()->getScalarSizeInBits(), n = 128 / bits;
    std::vector<int> mask(n, int(n));
    mask[0] = 0;
    return shuffle(as(v, ir.getIntNTy(bits)), nothing(bits), mask);
}

Value *frame::exact_vector(const exact::request &r) {
    exact_number(r);
    Value *now = slot_from_state(slot_v + r.rd);
    set_v(r.rd, now);
    return now;
}

// SAT of the host's VSCR is QC (exact.h): bytes of all ones added to themselves saturate.
void frame::raise_saturation(Value *mask) {
    llvm::FunctionType *t = llvm::FunctionType::get(xmm_type, {xmm_type}, false);
    llvm::CallInst *c = ir.CreateCall(t, llvm::InlineAsm::get(t, "vaddubs $0,$1,$1", "=v,v", true), {as_xmm(mask)});
    c->setDoesNotThrow();
}

// accesses

std::pair<Value *, Value *> frame::load_two(Value *at, bool whole) {
    auto apart = [&]() -> std::pair<Value *, Value *> {
        Value *first = guest_load(at, 64);
        return {first, guest_load(ir.CreateAdd(at, number(64, 8)), 64)};
    };
    if (!whole)
        return apart();
    llvm::BasicBlock *one = new_block(), *two = new_block(), *both = new_block();
    ir.CreateCondBr(test_aligned(at, 16), one, two);
    ir.SetInsertPoint(one);
    Value *all = guest_load_whole(at), *a = extract(all, 0), *b = extract(all, 1);
    llvm::BasicBlock *one_end = ir.GetInsertBlock();
    ir.CreateBr(both);
    ir.SetInsertPoint(two);
    auto [c, d] = apart();
    llvm::BasicBlock *two_end = ir.GetInsertBlock();
    ir.CreateBr(both);
    ir.SetInsertPoint(both);
    llvm::PHINode *first = ir.CreatePHI(ir.getInt64Ty(), 2), *second = ir.CreatePHI(ir.getInt64Ty(), 2);
    first->addIncoming(a, one_end), first->addIncoming(c, two_end);
    second->addIncoming(b, one_end), second->addIncoming(d, two_end);
    return {first, second};
}

// stq stores a pair of registers: what lies first is in the even one on a big host, in the odd one on a little one (Power ISA p. 89).
void frame::store_two(Value *at, Value *first, Value *second, bool whole) {
    auto apart = [&] {
        guest_store(at, first);
        guest_store(ir.CreateAdd(at, number(64, 8)), second);
    };
    if (!whole)
        return apart();
    llvm::BasicBlock *one = new_block(), *two = new_block(), *both = new_block();
    ir.CreateCondBr(test_aligned(at, 16), one, two);
    ir.SetInsertPoint(one);
    Value *low = reversed(first), *high = reversed(second);
    access("1:\tstq 8,0($2)", "{r8},{r9},b", "", ir.getVoidTy(), {opt.little ? high : low, opt.little ? low : high, at}, 1, effect::store);
    ir.CreateBr(both);
    ir.SetInsertPoint(two);
    apart();
    ir.CreateBr(both);
    ir.SetInsertPoint(both);
}

// control

void frame::call_region(Value *target) {
    Value *sp_before = x(sp);
    // the called code has jumped while its return address is still in x30, or its part of the stack is not given back
    region_frame::call_region(target, [&](Value *) {
        Value *link = field(offsetof(state, x) + 8 * 30, ir.getInt64Ty()), *now = field(offsetof(state, x) + 8 * sp, ir.getInt64Ty());
        return ir.CreateOr(ir.CreateICmpEQ(link, number(64, next)), ir.CreateICmpULT(now, sp_before));
    });
}

void frame::end_with(const char *routine, u64 at, llvm::ArrayRef<Value *> arguments) {
    std::vector<Value *> all{block_of_state};
    std::vector<llvm::Type *> types{ir.getPtrTy()};
    for (Value *v : arguments) {
        all.push_back(v);
        types.push_back(v->getType());
    }
    set_field(offsetof(state, pc), number(64, at));
    boundary();
    ir.CreateRet(ir.CreateCall(module.getOrInsertFunction(routine, llvm::FunctionType::get(ir.getInt64Ty(), types, false)), all));
    ended = true;
}

void frame::trap(arm64::trap what, u64 n) { end_with("p18_arm64_trap", pc, {number(64, u64(what)), number(64, n)}); }

void frame::trap_if(Value *when, arm64::trap what) {
    llvm::BasicBlock *bad = new_block(), *good = new_block();
    ir.CreateCondBr(when, bad, good);
    ir.SetInsertPoint(bad);
    trap(what);
    ended = false;
    ir.SetInsertPoint(good);
}

void frame::system_call(u64 n) { end_with("p18_arm64_syscall", next, {number(64, n)}); }

}  // namespace p18::arm64
