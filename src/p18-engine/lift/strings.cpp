// The family `strings` of instructions.tsv: movs, stos, lods, scas, cmps, alone and repeated, cld, std. Page numbers are
// those of the PDF of Intel's combined manual, 325462.
//
// A repeated instruction is a loop over its elements that writes RCX, RSI and RDI after each. A fault then finds them as the
// manual wants: "the source and destination registers point to the next string elements to be operated on, the EIP register
// points to the string instruction, and the ECX register has the value it held following the last successful iteration"
// (p. 1853). The flags of cmps and scas are written after the loop, since a fault in it leaves the old ones (p. 1855, 1857).
//
// movs and stos upwards go in blocks of 64 and 16 bytes where nobody can tell: no block has a byte in two pages, of either
// operand, so that when one faults its first element would have; and source and destination are so far apart that no byte
// of a block is read after one of the same block was written.
#include "lift.h"

namespace p18 {

using llvm::BasicBlock;
using llvm::Value;

namespace {

enum : u32 { rax = 0, rcx = 1, rsi = 6, rdi = 7, at_df = 10, page = 4096, large = 64, small = 16 };

// The registers of one string instruction have the width of its addresses, `a.address_size`, RCX too (p. 1853).
struct string {
    frame &f;
    const insn &i;
    Value *step;                                         // from one element to the next: by DF, p. 201

    string(frame &f, const insn &i) : f(f), i(i) {
        Value *down = f.ir.CreateICmpNE(f.ir.CreateAnd(f.eflags(), f.number(64, 1u << at_df)), f.number(64, 0));
        const u64 bytes = i.size / 8;
        step = f.ir.CreateSelect(down, number(-bytes), number(bytes));
    }
    llvm::ConstantInt *number(u64 v) const { return f.number(i.address_size, v); }
    Value *reg(u32 n) const { return f.gpr(n, i.address_size); }
    void move(u32 n, Value *by) const { f.set_gpr(n, f.ir.CreateAdd(reg(n), by)); }
    Value *load(u32 n) const { return f.guest_load(f.address(i.operands[n]), i.size); }
};

bool is_movs(u32 op) { return op == op_movsb || op == op_movsw || op == op_movsd_string || op == op_movsq; }
bool is_stos(u32 op) { return op == op_stosb || op == op_stosw || op == op_stosd || op == op_stosq; }
bool is_lods(u32 op) { return op == op_lodsb || op == op_lodsw || op == op_lodsd || op == op_lodsq; }
bool is_scas(u32 op) { return op == op_scasb || op == op_scasw || op == op_scasd || op == op_scasq; }
bool is_cmps(u32 op) { return op == op_cmpsb || op == op_cmpsw || op == op_cmpsd_string || op == op_cmpsq; }

// What scas and cmps compare: the first less the second gives the flags.
struct compared {
    Value *a = nullptr, *b = nullptr;
};

// One element, and RSI and RDI after it. The operands stand in the manual's order: RDI's first with movs, RSI's with cmps.
compared element(const string &s) {
    const insn &i = s.i;
    frame &f = s.f;
    compared c;
    if (is_movs(i.op)) {
        f.guest_store(f.address(i.operands[0]), s.load(1));
    } else if (is_stos(i.op)) {
        f.guest_store(f.address(i.operands[0]), f.gpr(rax, i.size));
    } else if (is_lods(i.op)) {
        f.set_gpr(rax, s.load(1));
    } else if (is_scas(i.op)) {
        c = {f.gpr(rax, i.size), s.load(1)};
    } else {
        c.a = s.load(0);
        c.b = s.load(1);
    }
    if (!is_stos(i.op) && !is_scas(i.op))
        s.move(rsi, s.step);
    if (!is_lods(i.op))
        s.move(rdi, s.step);
    return c;
}

// The bytes from an address to the end of its page.
Value *room(const string &s, u32 n) { return s.f.ir.CreateSub(s.number(page), s.f.ir.CreateAnd(s.reg(n), s.number(page - 1))); }

// `bytes` of movs or stos at once, inside one page of each operand, and the registers after them.
void block(const string &s, u32 bytes, Value *pattern) {
    frame &f = s.f;
    llvm::IRBuilder<> &ir = f.ir;
    const operand *from = pattern ? nullptr : &s.i.operands[1];
    std::vector<Value *> v;
    auto at = [&](const operand &o, u32 k) { return ir.CreateAdd(f.address(o), f.number(64, k)); };
    for (u32 k = 0; k < bytes; k += 16)
        v.push_back(pattern ? pattern : f.guest_load(at(*from, k), 128));
    for (u32 k = 0; k < bytes; k += 16)
        f.guest_store(at(s.i.operands[0], k), v[k / 16]);
    s.move(rcx, s.number(-u64{bytes / (s.i.size / 8)}));
    if (from)
        s.move(rsi, s.number(bytes));
    s.move(rdi, s.number(bytes));
}

// The way in blocks, for a count that is not 0; goes to `singly` with a count that is not 0 either, or to `after`.
void in_blocks(const string &s, BasicBlock *singly, BasicBlock *after) {
    frame &f = s.f;
    llvm::IRBuilder<> &ir = f.ir;
    const bool copies = is_movs(s.i.op);
    const u32 bytes = s.i.size / 8;
    Value *upwards = ir.CreateICmpEQ(s.step, s.number(bytes));
    Value *use = ir.CreateAnd(upwards, ir.CreateICmpUGE(s.reg(rcx), s.number(small / bytes)));
    Value *pattern = nullptr;
    if (copies) {                                        // also right where the destination is the lower one: the difference is large then
        use = ir.CreateAnd(use, ir.CreateICmpUGE(ir.CreateSub(s.reg(rdi), s.reg(rsi)), s.number(large)));
    } else {
        Value *lane = ir.CreateZExt(f.gpr(rax, s.i.size), ir.getInt64Ty());
        lane = ir.CreateMul(lane, f.number(64, s.i.size == 64 ? 1 : ~u64{0} / ((u64{1} << s.i.size) - 1)));
        pattern = ir.CreateVectorSplat(2, lane);
    }
    BasicBlock *next = f.new_block(), *few = f.new_block(), *single = f.new_block();
    BasicBlock *large_one = f.new_block(), *small_one = f.new_block(), *not_large = f.new_block();
    ir.CreateCondBr(use, next, singly);

    ir.SetInsertPoint(next);                             // the count is not 0
    Value *space = room(s, rdi), *count = s.reg(rcx);
    if (copies)
        space = ir.CreateBinaryIntrinsic(llvm::Intrinsic::umin, space, room(s, rsi));
    ir.CreateCondBr(ir.CreateAnd(ir.CreateICmpUGE(count, s.number(large / bytes)), ir.CreateICmpUGE(space, s.number(large))), large_one, not_large);
    ir.SetInsertPoint(not_large);
    ir.CreateCondBr(ir.CreateICmpUGE(count, s.number(small / bytes)), few, singly);
    ir.SetInsertPoint(few);
    ir.CreateCondBr(ir.CreateICmpUGE(space, s.number(small)), small_one, single);

    ir.SetInsertPoint(large_one);
    block(s, large, pattern);
    ir.CreateCondBr(ir.CreateICmpEQ(s.reg(rcx), s.number(0)), after, next);
    ir.SetInsertPoint(small_one);
    block(s, small, pattern);
    ir.CreateCondBr(ir.CreateICmpEQ(s.reg(rcx), s.number(0)), after, next);
    ir.SetInsertPoint(single);                           // at the end of a page, or across it
    element(s);
    s.move(rcx, s.number(~u64{0}));
    ir.CreateCondBr(ir.CreateICmpEQ(s.reg(rcx), s.number(0)), after, next);
}

void repeated(const string &s) {
    frame &f = s.f;
    llvm::IRBuilder<> &ir = f.ir;
    const insn &i = s.i;
    const bool compares = is_scas(i.op) || is_cmps(i.op);
    BasicBlock *some = f.new_block(), *singly = f.new_block(), *after = f.new_block();
    ir.CreateCondBr(ir.CreateICmpEQ(s.reg(rcx), s.number(0)), after, some);      // "WHILE CountReg != 0", p. 1853
    ir.SetInsertPoint(some);
    // with a base in FS or GS the registers do not tell the page and the distance
    const bool plain = is_stos(i.op) || (is_movs(i.op) && i.operands[1].segment != seg_fs && i.operands[1].segment != seg_gs);
    if (plain)
        in_blocks(s, singly, after);
    else
        ir.CreateBr(singly);

    ir.SetInsertPoint(singly);
    compared c = element(s);
    s.move(rcx, s.number(~u64{0}));
    Value *end = ir.CreateICmpEQ(s.reg(rcx), s.number(0));
    if (!compares) {
        ir.CreateCondBr(end, after, singly);
    } else {
        BasicBlock *over = f.new_block();
        Value *equal = ir.CreateICmpEQ(c.a, c.b);        // ZF: repe goes on while it is 1, repne while it is 0, p. 1855, 1857
        ir.CreateCondBr(ir.CreateOr(end, i.prefixes & prefix_repne ? equal : ir.CreateNot(equal)), over, singly);
        ir.SetInsertPoint(over);
        f.set_flags_sub(c.a, c.b, ir.CreateSub(c.a, c.b));
        ir.CreateBr(after);
    }
    ir.SetInsertPoint(after);
}

}  // namespace

outcome lift_strings(frame &f, const insn &i) {
    if (i.op == op_cld || i.op == op_std) {
        f.set_eflags(f.number(64, i.op == op_std ? 1u << at_df : 0), 1u << at_df);
        return outcome::translated;
    }
    if (!is_movs(i.op) && !is_stos(i.op) && !is_lods(i.op) && !is_scas(i.op) && !is_cmps(i.op))
        return outcome::not_translated;
    string s(f, i);
    if (i.prefixes & (prefix_rep | prefix_repne)) {      // either one is rep with movs, stos and lods
        repeated(s);
    } else if (compared c = element(s); c.a) {
        f.set_flags_sub(c.a, c.b, f.ir.CreateSub(c.a, c.b));
    }
    return outcome::translated;
}

}  // namespace p18
