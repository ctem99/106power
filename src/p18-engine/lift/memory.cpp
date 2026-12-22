// Guest memory. Every access is a piece of assembly LLVM neither drops nor moves, with its entry in the fault map; the
// byte order of the host is decided here (guest_load, guest_store, guest_exchange, reversed) and nowhere else.
//
// The fault map, section p18map, has for each instruction that can fault, from a multiple of 8 on:
//   u64  the host address of the instruction
//   u64  the guest address of the instruction it belongs to; 0: state.rip has it
//   u8   n, then n pairs of u8: which guest value, and the host register it is in. 0-15 a general register, 16-20
//        flag_kind, flag_result, flag_operand, flag_bits, other_flags, each in a GPR; 32-47 an XMM register in a VSR
//        (0-63). What is not named is in the state block.
#include "lift.h"

namespace p18 {

using llvm::Value;

std::string frame::map_entry(u32 label, u64 at, const std::vector<std::pair<u32, std::string>> &registers) const {
    std::string s = "\n\t.pushsection p18map,\"a\",@progbits\n\t.balign 8\n\t.8byte " + std::to_string(label) + "b\n\t.8byte " +
                    std::to_string(at) + "\n\t.byte " + std::to_string(registers.size());
    for (const auto &[n, r] : registers)
        s += "\n\t.byte " + std::to_string(n) + "," + r;
    return s + "\n\t.popsection";
}

Value *frame::access(const std::string &text, const std::string &constraints, const std::string &clobbers, llvm::Type *type,
                     values operands, u32 labels) {
    std::vector<llvm::Type *> types;
    for (Value *v : operands)
        types.push_back(v->getType());
    llvm::FunctionType *t = llvm::FunctionType::get(type, types, false);
    // stands for the access until finish() knows which values to name
    llvm::CallInst *c = ir.CreateCall(t, llvm::InlineAsm::get(t, text, constraints, true), operands);
    accesses.push_back({c, text, constraints, clobbers, labels, pc});
    return c;
}

// A number as 64 bits whose upper ones are of no account.
Value *frame::wide(Value *v) {
    if (auto *t = llvm::dyn_cast<llvm::TruncInst>(v); t && t->getSrcTy()->isIntegerTy(64))
        return t->getOperand(0);
    return ir.CreateZExt(v, ir.getInt64Ty());
}

Value *frame::reversed(Value *v) {
    return opt.little || v->getType()->isIntegerTy(8) ? v : ir.CreateUnaryIntrinsic(llvm::Intrinsic::bswap, v);
}

static char letter(u32 bits) { return bits == 8 ? 'b' : bits == 16 ? 'h' : bits == 32 ? 'w' : 'd'; }

Value *frame::guest_load(Value *at, u32 bits) {
    if (bits == 128)
        return reversed(access("1:\tlxvd2x ${0:x},0,$1", "=^wa,r", "", xmm_type, {at}));
    std::string name = std::string("l") + letter(bits) + (bits == 8 ? "zx" : !opt.little ? "brx" : bits == 64 ? "x" : "zx");
    Value *v = access("1:\t" + name + " $0,0,$1", "=r,r", "", ir.getInt64Ty(), {at});
    if (bits == 64)
        return v;
    llvm::cast<llvm::CallInst>(v)->addRetAttr(                              // the load clears the bits above
        llvm::Attribute::get(ir.getContext(), llvm::Attribute::Range, llvm::ConstantRange(llvm::APInt(64, 0), llvm::APInt(64, u64{1} << bits))));
    return ir.CreateTrunc(v, ir.getIntNTy(bits));
}

void frame::guest_store(Value *at, Value *v) {
    u32 bits = u32(v->getType()->getPrimitiveSizeInBits());
    if (bits == 128) {
        access("1:\tstxvd2x ${0:x},0,$1", "^wa,r", "", ir.getVoidTy(), {reversed(as_xmm(v)), at});
        return;
    }
    std::string name = std::string("st") + letter(bits) + (bits == 8 || opt.little ? "x" : "brx");
    access("1:\t" + name + " $0,0,$1", "r,r", "", ir.getVoidTy(), {wide(v), at});
}

Value *frame::test_aligned(Value *at, u32 bytes) {
    return ir.CreateICmpEQ(ir.CreateAnd(at, number(64, bytes - 1)), number(64, 0));
}

// sync on both sides: x86 lets no load or store pass a locked instruction. An operand that is not aligned traps in the
// reserve instructions and goes to a routine.
Value *frame::guest_exchange(Value *at, Value *v) {
    u32 bits = v->getType()->getIntegerBitWidth();
    llvm::Type *type = v->getType();
    auto aligned = [&] {
        std::string name(1, letter(bits));
        Value *old = access("sync\n1:\tl" + name + "arx $0,0,$1\n2:\tst" + name + "cx. $2,0,$1\n\tbne- 1b\n\tsync", "=&r,r,r", "~{cr0}",
                            ir.getInt64Ty(), {at, wide(reversed(v))}, 2);
        return reversed(ir.CreateTrunc(old, type));
    };
    if (bits == 8)
        return aligned();
    llvm::BasicBlock *one = new_block(), *other = new_block(), *both = new_block();
    ir.CreateCondBr(test_aligned(at, bits / 8), one, other);
    ir.SetInsertPoint(one);
    Value *a = aligned();
    llvm::BasicBlock *one_end = ir.GetInsertBlock();
    ir.CreateBr(both);
    ir.SetInsertPoint(other);
    Value *b = ir.CreateTrunc(call_with_state("p18_exchange", ir.getInt64Ty(), {at, wide(v), number(64, bits / 8)}, false), type);
    ir.CreateBr(both);
    ir.SetInsertPoint(both);
    llvm::PHINode *old = ir.CreatePHI(type, 2);
    old->addIncoming(a, one_end);
    old->addIncoming(b, other);
    return old;
}

}  // namespace p18
