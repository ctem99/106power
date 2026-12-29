// Guest memory. Every access is a piece of assembly LLVM neither drops nor moves, with its entry in the fault map; the
// byte order of the host is decided here (guest_load, guest_store, guest_update, reversed) and nowhere else. Page numbers "ISA" are those of the PDF of Power ISA 2.07B.
//
// The fault map, section p18map, has for each instruction that can fault, from a multiple of 4 on:
//   s32  where the host's instruction is, counted from here
//   u64  the guest address of the instruction it belongs to; 0: state.rip has it. Kind 1: how far behind the host's instruction
//        the thread goes on if it has to leave the region
//   u8   the kind of the entry: what a fault has to do with the pairs. 0: put the values back. 1: a poll (region_frame::poll), which has none
//   u8   n, then n pairs of u8: which guest value, and the host register it is in. 0-15 a general register, 16-20
//        flag_kind, flag_result, flag_operand, flag_bits, other_flags, each in a GPR; 32-47 an XMM register in a VSR
//        (0-63). What is not named is in the state block.
#include "region.h"

#include <llvm/IR/MDBuilder.h>

namespace p18 {

using llvm::Value;

std::string region_frame::map_entry(u32 label, u64 at, const std::vector<std::pair<u32, std::string>> &registers) const {
    std::string s = "\n\t.pushsection p18map,\"a\",@progbits\n\t.balign 4\n\t.4byte " + std::to_string(label) + "b-.\n\t.8byte " +
                    std::to_string(at) + "\n\t.byte 0," + std::to_string(registers.size());
    for (const auto &[n, r] : registers)
        s += "\n\t.byte " + std::to_string(n) + "," + r;
    return s + "\n\t.popsection";
}

Value *region_frame::access(const std::string &text, const std::string &constraints, const std::string &clobbers, llvm::Type *type,
                     values operands, u32 labels, effect what) {
    std::vector<llvm::Type *> types;
    for (Value *v : operands)
        types.push_back(v->getType());
    llvm::FunctionType *t = llvm::FunctionType::get(type, types, false);
    // stands for the access until finish() knows which values to name
    llvm::CallInst *c = ir.CreateCall(t, llvm::InlineAsm::get(t, text, constraints, true), operands);
    accesses.push_back({c, text, constraints, clobbers, labels, pc, what});
    return c;
}

// A number as 64 bits whose upper ones are of no account.
Value *region_frame::wide(Value *v) {
    if (auto *t = llvm::dyn_cast<llvm::TruncInst>(v); t && t->getSrcTy()->isIntegerTy(64))
        return t->getOperand(0);
    return ir.CreateZExt(v, ir.getInt64Ty());
}

Value *region_frame::reversed(Value *v) {
    return shared.little || v->getType()->isIntegerTy(8) ? v : ir.CreateUnaryIntrinsic(llvm::Intrinsic::bswap, v);
}

static char letter(u32 bits) { return bits == 8 ? 'b' : bits == 16 ? 'h' : bits == 32 ? 'w' : 'd'; }

Value *region_frame::guest_load(Value *at, u32 bits) {
    if (bits == 128)
        return reversed(access("1:\tlxvd2x ${0:x},0,$1", "=^wa,r", "", xmm_type, {at}, 1, effect::load));
    std::string name = std::string("l") + letter(bits) + (bits == 8 ? "zx" : !shared.little ? "brx" : bits == 64 ? "x" : "zx");
    Value *v = access("1:\t" + name + " $0,0,$1", "=r,r", "", ir.getInt64Ty(), {at}, 1, effect::load);
    if (bits == 64)
        return v;
    llvm::cast<llvm::CallInst>(v)->addRetAttr(                              // the load clears the bits above
        llvm::Attribute::get(ir.getContext(), llvm::Attribute::Range, llvm::ConstantRange(llvm::APInt(64, 0), llvm::APInt(64, u64{1} << bits))));
    return ir.CreateTrunc(v, ir.getIntNTy(bits));
}

// lq is one access when it is aligned (ISA p. 768), which is not said of a VSX load. It fills a pair of registers: the low
// half, which lies first, is in the even one on a big host, in the odd one on a little one (ISA p. 89).
Value *region_frame::guest_load_whole(Value *at) {
    llvm::Type *i64 = ir.getInt64Ty();
    Value *pair = access("1:\tlq 8,0($2)", "=&{r8},=&{r9},b", "", llvm::StructType::get(i64, i64), {at}, 1, effect::load);
    Value *low = ir.CreateExtractValue(pair, shared.little ? 1 : 0), *high = ir.CreateExtractValue(pair, shared.little ? 0 : 1);
    return reversed(insert(insert(llvm::PoisonValue::get(xmm_type), low, 0), high, 1));
}

void region_frame::guest_store(Value *at, Value *v) {
    u32 bits = u32(v->getType()->getPrimitiveSizeInBits());
    if (bits == 128) {
        access("1:\tstxvd2x ${0:x},0,$1", "^wa,r", "", ir.getVoidTy(), {reversed(as_xmm(v)), at}, 1, effect::store);
        return;
    }
    std::string name = std::string("st") + letter(bits) + (bits == 8 || shared.little ? "x" : "brx");
    access("1:\t" + name + " $0,0,$1", "r,r", "", ir.getVoidTy(), {wide(v), at}, 1, effect::store);
}

Value *region_frame::test_aligned(Value *at, u32 bytes) {
    return ir.CreateICmpEQ(ir.CreateAnd(at, number(64, bytes - 1)), number(64, 0));
}

// Locked instructions. sync on both sides: x86 lets no load or store pass one, and lwsync would let a later load pass the
// store (ISA p. 818). An operand that is not aligned traps in the reserve instructions and goes to a routine.

Value *region_frame::guest_exchange(Value *at, Value *v) { return guest_update(at, update::put, v); }

Value *region_frame::guest_update(Value *at, update how, Value *v, Value *expected, const char *before, const char *after) {
    u32 bits = v->getType()->getIntegerBitWidth();
    llvm::Type *type = v->getType();
    if (bits == 8)
        return update_aligned(at, how, v, expected, before, after);
    llvm::BasicBlock *one = new_block(), *other = new_block(), *both = new_block();
    ir.CreateCondBr(test_aligned(at, bits / 8), one, other);
    ir.SetInsertPoint(one);
    Value *a = update_aligned(at, how, v, expected, before, after);
    llvm::BasicBlock *one_end = ir.GetInsertBlock();
    ir.CreateBr(both);
    ir.SetInsertPoint(other);
    Value *c = call_with_state("p18_update", ir.getInt64Ty(),
                               {at, number(64, bits / 8), number(64, u64(how)), wide(v), expected ? wide(expected) : number(64, 0)}, false);
    effects[llvm::cast<llvm::Instruction>(c)] = effect::fence;
    Value *b = ir.CreateTrunc(c, type);
    ir.CreateBr(both);
    ir.SetInsertPoint(both);
    llvm::PHINode *old = ir.CreatePHI(type, 2);
    old->addIncoming(a, one_end);
    old->addIncoming(b, other);
    return old;
}

// Assembly that puts the number in register `from` into `to` with its bytes turned and the bits above it clear. r0 is lost.
static std::string turned(u32 bits, const std::string &to, const std::string &from) {
    auto word = [](const std::string &t, const std::string &f) {
        return "rotlwi " + t + "," + f + ",8\n\trlwimi " + t + "," + f + ",24,0,7\n\trlwimi " + t + "," + f + ",24,16,23\n\t";
    };
    if (bits == 16)
        return "rlwinm " + to + "," + from + ",8,16,23\n\trlwimi " + to + "," + from + ",24,24,31\n\t";
    if (bits == 32)
        return word(to, from);
    return "srdi 0," + from + ",32\n\t" + word(to, "0") + word("0", from) + "rldimi " + to + ",0,32,0\n\t";
}

// One loop of larx, the operation and stcx. on numbers as they lie in memory. add, negate and the greater or less of two need them turned: on a host
// of the other byte order the number is loaded and turned by one instruction, and it and its successor are turned back
// before the reservation, which then lasts for a compare only; when the number has changed meanwhile, all is done again.
// Loading it turned under the reservation would save one of the two, and the ISA allows it (p. 774 "guarantees that the
// accesses are performed in program order", p. 778 "always lost if the word is modified"); but QEMU's stcx. asks only
// whether the number larx gave is there again, and what was loaded between the two may have been another one.
Value *region_frame::update_aligned(Value *at, update how, Value *v, Value *expected, const char *before, const char *after) {
    u32 bits = v->getType()->getIntegerBitWidth();
    const bool turn = !shared.little && bits > 8;
    const std::string name(1, letter(bits));
    llvm::Type *i64 = ir.getInt64Ty(), *type = v->getType();
    const bool chooses = how >= update::signed_max;      // of the old number and `v`, which is extended to 64 bits for it
    const bool with_sign = how == update::signed_max || how == update::signed_min;
    if (chooses)
        v = with_sign ? ir.CreateSExt(v, i64) : ir.CreateZExt(v, i64);
    auto choice = [&](const std::string &to, const std::string &old, const std::string &other) {
        const bool most = how == update::signed_max || how == update::unsigned_max;
        std::string text, number = old;
        if (with_sign && bits < 64)
            text = "exts" + name + " " + to + "," + old + "\n\t", number = to;
        return text + (with_sign ? "cmpd " : "cmpld ") + number + "," + other + "\n\tisel " + to + "," + other + "," + old + (most ? ",0" : ",1");
    };
    if (turn && (how == update::add || how == update::negate || chooses)) {
        const std::string made = how == update::add ? "add $2,$0,$5" : how == update::negate ? "neg $2,$0" : choice("$2", "$0", "$5");
        Value *all = access(std::string(before) + "1:\tl" + name + "brx $0,0,$4\n\t" + made + "\n\t" +
                                turned(bits, "$1", "$0") + turned(bits, "$3", "$2") + "\n2:\tl" + name + "arx 0,0,$4\n\tcmpd 0,$1\n\tbne- 1b\n3:\tst" +
                                name + "cx. $3,0,$4\n\tbne- 2b" + after,
                            chooses ? "=&r,=&r,=&r,=&r,r,b" : "=&r,=&r,=&r,=&r,r,r", "~{cr0},~{r0}", llvm::StructType::get(i64, i64, i64, i64), {at, wide(v)}, 3, effect::fence);
        return ir.CreateTrunc(ir.CreateExtractValue(all, 0), type);
    }
    static const char *const made[] = {"", "add 0,$0,$2", "and 0,$0,$2", "or 0,$0,$2", "xor 0,$0,$2", "neg 0,$0",
                                       "cmpd $0,$3\n\tisel 0,$2,$0,2"};           // compare: `v` when equal, else the old one
    std::string text = std::string(before) + "1:\tl" + name + "arx $0,0,$1\n\t", constraints = "=&r,r,r";
    std::vector<Value *> operands{at, chooses ? v : wide(reversed(v))};
    if (chooses) {
        text += choice("0", "$0", "$2") + "\n2:\tst" + name + "cx. 0,0,$1";
        constraints = "=&r,r,b";
    } else if (how == update::put) {
        text += "\n2:\tst" + name + "cx. $2,0,$1";
    } else {
        text += std::string(made[u32(how)]) + "\n2:\tst" + name + "cx. 0,0,$1";
    }
    if (how == update::compare) {
        constraints = "=&r,r,b,r";                       // isel takes register 0 for the number 0
        operands.push_back(ir.CreateZExt(reversed(expected), i64));      // larx clears the bits above
    }
    Value *old = access(text + "\n\tbne- 1b" + after, constraints, how == update::put ? "~{cr0}" : "~{cr0},~{r0}", i64, operands, 2, effect::fence);
    auto number = [&] { return reversed(ir.CreateTrunc(old, type)); };
    if (turn && how == update::compare)
        return found(ir.CreateICmpEQ(old, operands[2]), expected, number);
    return number();
}

// What a compare found in memory: where that is what it expected, `expected`, and `other` has nothing to turn.
Value *region_frame::found(Value *same, Value *expected, llvm::function_ref<Value *()> other) {
    llvm::BasicBlock *before = ir.GetInsertBlock(), *differs = new_block(), *done = new_block();
    ir.CreateCondBr(same, done, differs, llvm::MDBuilder(ir.getContext()).createLikelyBranchWeights());
    ir.SetInsertPoint(differs);
    Value *v = other();
    llvm::BasicBlock *end = ir.GetInsertBlock();
    ir.CreateBr(done);
    ir.SetInsertPoint(done);
    llvm::PHINode *old = ir.CreatePHI(expected->getType(), 2);
    old->addIncoming(expected, before);
    old->addIncoming(v, end);
    return old;
}

// The low half lies first in memory: in the even register of a pair on a big host, in the odd one on a little one.
Value *region_frame::guest_compare_128(Value *at, Value *v, Value *expected, const char *before, const char *after) {
    llvm::Type *i64 = ir.getInt64Ty();
    auto part = [&](Value *of, bool even) { return reversed(extract(of, even == shared.little ? 1 : 0)); };
    Value *even = part(expected, true), *odd = part(expected, false);
    Value *old = access(std::string(before) + "1:\tlqarx 8,0,$2\n\txor 10,8,$5\n\txor 11,9,$6\n\tor. 10,10,11\n\tisel 10,$3,8,2\n\tisel 11,$4,9,2\n"
                        "2:\tstqcx. 10,0,$2\n\tbne- 1b" + after,
                        "=&{r8},=&{r9},r,b,b,r,r", "~{cr0},~{r10},~{r11}", llvm::StructType::get(i64, i64),
                        {at, part(v, true), part(v, false), even, odd}, 2, effect::fence);
    Value *old_even = ir.CreateExtractValue(old, 0), *old_odd = ir.CreateExtractValue(old, 1);
    auto number = [&] {
        Value *low = insert(llvm::PoisonValue::get(xmm_type), reversed(shared.little ? old_odd : old_even), 0);
        return insert(low, reversed(shared.little ? old_even : old_odd), 1);
    };
    if (shared.little)
        return number();
    return found(ir.CreateAnd(ir.CreateICmpEQ(old_even, even), ir.CreateICmpEQ(old_odd, odd)), expected, number);
}

void region_frame::barrier(const char *instruction) {
    llvm::FunctionType *t = llvm::FunctionType::get(ir.getVoidTy(), false);
    llvm::CallInst *c = ir.CreateCall(t, llvm::InlineAsm::get(t, instruction, "~{memory}", true));
    effects[c] = effect::fence;
}

void region_frame::guest_fence() { barrier("sync"); }

}  // namespace p18
